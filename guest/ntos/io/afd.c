/*
 * the socket driver, \Device\Afd. each socket file is bound to a non blocking
 * host socket. an operation that would block becomes a request queued on its
 * socket, and the host watches the socket; when the watch fires, the worker
 * retries the requests, records WSAEventSelect events and wakes the threads in
 * select or WSAPoll.
 *
 * requests complete like any overlapped i/o: status block, event, apc or the
 * file's completion port. data moves through one bounce buffer, so the driver
 * works under one lock.
 */
#include "../ntos.h"

#include <mime/afd.h>
#include <mime/dhcp6.h>

#define AFD_CHUNK 65536
#define AFD_MAX_BUFFERS 1024
#define AFD_MAX_POLL 1024
#define AFD_EVENTS_BATCH 256
#define AFD_MAX_ANSWERS 64
#define AFD_MAX_INTERFACES 64
#define AFD_CONFIG_SIZE 65536

#define IOCTL_AFD_NATIVE_RECEIVE 0x12017
#define IOCTL_AFD_NATIVE_RECEIVE_DATAGRAM 0x1201B
#define IOCTL_AFD_NATIVE_POLL 0x12024
#define AFD_NATIVE_OVERLAPPED 0x2
#define TDI_RECEIVE_EXPEDITED 0x40
#define TDI_RECEIVE_PEEK 0x80
#define AFD_POLL_RECEIVE 0x01
#define AFD_POLL_RECEIVE_EXPEDITED 0x02
#define AFD_POLL_SEND 0x04
#define AFD_POLL_DISCONNECT 0x08
#define AFD_POLL_ABORT 0x10
#define AFD_POLL_LOCAL_CLOSE 0x20
#define AFD_POLL_CONNECT 0x40
#define AFD_POLL_ACCEPT 0x80
#define AFD_POLL_CONNECT_FAIL 0x100

#define WSAEWOULDBLOCK 10035
#define WSAEALREADY 10037
#define WSAEINVAL 10022
#define WSAEFAULT 10014
#define WSAENOTSOCK 10038
#define WSAEMSGSIZE 10040
#define WSAEOPNOTSUPP 10045
#define WSAEADDRNOTAVAIL 10049
#define WSAEISCONN 10056
#define WSAENOTCONN 10057
#define WSAESHUTDOWN 10058
#define WSAECONNABORTED 10053
#define WSAECONNRESET 10054
#define WSAECONNREFUSED 10061
#define WSAENOBUFS 10055

#define MSG_OOB 0x1
#define MSG_PEEK 0x2
#define MSG_DONTROUTE 0x4
#define MSG_WAITALL 0x8
#define MSG_TRUNC 0x100
#define MSG_CTRUNC 0x200

#define SOCK_STREAM 1
#define SOCK_DGRAM 2

#define FD_READ 0x01
#define FD_WRITE 0x02
#define FD_OOB 0x04
#define FD_ACCEPT 0x08
#define FD_CONNECT 0x10
#define FD_CLOSE 0x20
#define FD_ALL 0x3FF
#define FD_CONNECT_BIT 4
#define FD_CLOSE_BIT 5

#define FILE_DEVICE_NETWORK 0x12
#define FILE_DEVICE_NAMED_PIPE 0x11

MIME_STATIC_ASSERT(MIME_AFD_OPT_ATMARK == MIME_NET_OPT_ATMARK && MIME_AFD_OPT_ERROR == MIME_NET_OPT_ERROR &&
                       MIME_AFD_OPT_RECV_FIRST == MIME_NET_OPT_RECV_FIRST &&
                       MIME_AFD_OPT_RECV_LAST == MIME_NET_OPT_RECV_LAST,
                   "afd options are the host's");
MIME_STATIC_ASSERT(sizeof(MIME_AFD_ADDRESS) == sizeof(MimeNetAddr), "afd addresses are the host's");
MIME_STATIC_ASSERT(sizeof(MIME_AFD_INTERFACE) == sizeof(MimeNetInterface), "afd interfaces are the host's");
MIME_STATIC_ASSERT(sizeof(MIME_AFD_CONFIG) == sizeof(MimeNetConfig) && sizeof(MIME_AFD_LINK) == sizeof(MimeNetLink) &&
                       sizeof(MIME_AFD_LINK_ADDRESS) == sizeof(MimeNetAddress) &&
                       sizeof(MIME_AFD_ROUTE) == sizeof(MimeNetRoute) && MIME_AFD_MAX_DNS == MIME_NET_MAX_DNS,
                   "the afd configuration is the host's");
MIME_STATIC_ASSERT(MIME_AFD_IF_RUNNING == MIME_NET_IF_RUNNING && MIME_AFD_IF_VIRTUAL == MIME_NET_IF_VIRTUAL &&
                       MIME_AFD_LINK_PPP == MIME_NET_LINK_PPP && MIME_AFD_ADDR_TENTATIVE == MIME_NET_ADDR_TENTATIVE &&
                       MIME_AFD_ROUTE_RA == MIME_NET_ROUTE_RA,
                   "afd flags are the host's");

enum { AFD_RECV, AFD_SEND, AFD_CONNECT, AFD_ACCEPT };
enum { AFD_BLOCKED, AFD_DONE, AFD_MOVED };

typedef struct AFD_REQUEST {
    LIST_ENTRY Links;
    ULONG Kind;
    PEPROCESS Process;
    PETHREAD Thread;
    PVOID ApcRoutine;
    PFILE_OBJECT File;
    PKEVENT Event;
    PVOID ApcContext;
    PIO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    ULONG_PTR Information;
    BOOLEAN Pending; /* went pending, so even a failure reaches the apc or port */
    BOOLEAN AcceptRemoteOnly;
    ULONG Flags; /* MSG_* */
    ULONG Total;
    ULONG Transferred;
    PVOID From;        /* receive: the caller's sockaddr and its length */
    PVOID FromLength;
    LONG FromCapacity;
    PVOID Control;     /* WSARecvMsg: the caller's control buffer, its length and its flags */
    PVOID ControlLength;
    PVOID MessageFlags;
    ULONG ControlCapacity;
    BOOLEAN Narrow;    /* the records of a 32-bit program */
    BOOLEAN HasTo;
    MIME_AFD_ADDRESS To; /* send: a datagram's destination */
    PFILE_OBJECT Accept;  /* accept: the socket taking the connection */
    PVOID AcceptAddresses;
    ULONG Count;
    UCHAR CountKind; /* the kind its bytes count as, plus one, or 0. */
    MIME_AFD_BUFFER Buffers[];
} AFD_REQUEST;

typedef struct AFD_SOCKET {
    LIST_ENTRY Links;
    ULONG Host; /* the host socket, 0 before IOCTL_AFD_CREATE */
    ULONG ProcessId; /* the opening process */
    ULONG Family;
    ULONG Type;
    ULONG Protocol;
    ULONG State;
    BOOLEAN Closed;
    BOOLEAN Bound;
    BOOLEAN NonBlocking;
    BOOLEAN UdpConnReset;
    BOOLEAN UdpDisconnected;
    BOOLEAN ShutRead;
    BOOLEAN ShutWrite;
    BOOLEAN Hup;    /* the peer ended the stream and nothing remains to read */
    BOOLEAN PeerClosed; /* the peer ended the stream, possibly with data still queued */
    BOOLEAN Broken; /* the connection broke */
    BOOLEAN ConnectFailed;
    BOOLEAN ConnectReport; /* FD_CONNECT is due */
    BOOLEAN CloseReported;
    LONG BrokenError;
    LONG ConnectError;
    LONG SoError; /* the pending error SO_ERROR reports */
    ULONG64 ConnectTime;
    LIST_ENTRY Receivers;
    LIST_ENTRY UrgentReceivers;
    LIST_ENTRY Senders;
    LIST_ENTRY Connects;
    LIST_ENTRY Accepters;
    AFD_REQUEST *PendingAccept;
    PKEVENT SelectEvent;
    ULONG SelectMask;
    ULONG Enabled;
    ULONG Recorded;
    LONG Errors[10];
    ULONG64 Polls; /* host polls since the last statistics dump */
    ULONG PollEvents, PollRevents; /* the last one */
} AFD_SOCKET;

typedef struct AFD_NATIVE_ENTRY {
    PFILE_OBJECT File;
    ULONG64 Handle;
    ULONG Events;
} AFD_NATIVE_ENTRY;

typedef struct AFD_NATIVE_POLL {
    LIST_ENTRY Links;
    AFD_REQUEST *Request;
    PVOID Output;
    PUCHAR Image;
    ULONG Count, PointerSize;
    ULONG64 Deadline;
    BOOLEAN Unique;
    AFD_NATIVE_ENTRY Entries[];
} AFD_NATIVE_POLL;

static ULONG native_interest(AFD_SOCKET *socket);

/* a thread in select or WSAPoll, woken whenever the worker ran. */
typedef struct AFD_POLLER {
    LIST_ENTRY Links;
    KEVENT Wake;
} AFD_POLLER;

/* a thread waiting for a host name. */
typedef struct AFD_RESOLVER {
    LIST_ENTRY Links;
    ULONG Id;
    BOOLEAN Done;
    KEVENT Wake;
} AFD_RESOLVER;

static PDEVICE_OBJECT g_device;
static KMUTEX g_lock;
static KEVENT g_work;
static LIST_ENTRY g_sockets;
static LIST_ENTRY g_pollers;
static LIST_ENTRY g_native_polls;
static LIST_ENTRY g_resolvers;
static PUCHAR g_bounce;
/* host arguments live in the kernel image, which is physically contiguous. */
static MIME_AFD_ADDRESS g_addr __attribute__((aligned(16)));
static MimeNetPoll g_poll __attribute__((aligned(16)));
static MimeNetPoll g_poll_entries[AFD_MAX_POLL] __attribute__((aligned(16)));
static ULONG g_events[AFD_EVENTS_BATCH] __attribute__((aligned(16)));
static MimeNetRecvInfo g_info __attribute__((aligned(16)));
_Static_assert(sizeof(MimeDhcp6Snapshot) <= PAGE_SIZE, "DHCPv6 snapshot fits in a page");
static MimeDhcp6Snapshot *g_dhcp6_spare;

static void lock(void)
{
    KeWaitForSingleObject(&g_lock, Executive, KernelMode, FALSE, nullptr);
}

static void unlock(void)
{
    KeReleaseMutex(&g_lock, FALSE);
}

/* returns 0 or the winsock error. */
static LONG host6(ULONG64 nr, ULONG64 a1, ULONG64 a2, ULONG64 a3, ULONG64 a4, ULONG64 a5, ULONG64 a6, ULONG64 *value)
{
    ULONG64 v = 0;
    ULONG64 hs = HalHypercallUnlocked(nr, a1, a2, a3, a4, a5, a6, &v);
    if (value)
        *value = v;
    if (hs == MIME_HC_STATUS_OK)
        return 0;
    if (hs == MIME_HC_STATUS_NET_ERROR)
        return (LONG)v;
    return hs == MIME_HC_STATUS_UNSUPPORTED ? 10045 : WSAEINVAL;
}

static LONG host(ULONG64 nr, ULONG64 a1, ULONG64 a2, ULONG64 a3, ULONG64 a4, ULONG64 a5, ULONG64 *value)
{
    return host6(nr, a1, a2, a3, a4, a5, 0, value);
}

static ULONG64 pa(const void *p)
{
    return HalPhysicalOf(p);
}

/* ------------------------------------------------------------ requests */

static NTSTATUS attach_copy(PEPROCESS process, PVOID dst, const void *src, SIZE_T length, BOOLEAN to_user)
{
    if (!length)
        return STATUS_SUCCESS;
    if (process == PsCurrentProcess())
        return to_user ? MimeCopyToUser(dst, src, length) : MimeCopyFromUser(dst, src, length);
    if (to_user)
        return IopCopyToProcess(process, dst, src, length);
    PKPROCESS state;
    KeStackAttachProcess(&process->Pcb, &state);
    NTSTATUS status = to_user ? MimeCopyToUser(dst, src, length) : MimeCopyFromUser(dst, src, length);
    KeUnstackDetachProcess(&state);
    return status;
}

static AFD_REQUEST *new_request(PFILE_OBJECT file, ULONG kind, ULONG count, HANDLE event, PVOID apc_routine,
                                PVOID apc_context, PIO_STATUS_BLOCK iosb, NTSTATUS *status)
{
    AFD_REQUEST *r = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED,
                                     sizeof(*r) + count * sizeof(MIME_AFD_BUFFER),
                                     KI_TAG('A', 'f', 'd', 'R'));
    if (!r) {
        *status = STATUS_INSUFFICIENT_RESOURCES;
        return nullptr;
    }
    memset(r, 0, sizeof(*r));
    if (event) {
        *status = ObReferenceHandleFor(event, EVENT_MODIFY_STATE, ExEventType, KeGetPreviousMode(), &r->Event);
        if (!NT_SUCCESS(*status)) {
            ExFreePool(r);
            return nullptr;
        }
        KeClearEvent(r->Event);
    }
    r->Kind = kind;
    r->Count = count;
    r->CountKind = IopTakeCountKind();
    r->Process = PsCurrentProcess();
    ObReferenceObject(r->Process);
    r->Thread = PsCurrentThread();
    ObReferenceObject(r->Thread);
    r->ApcRoutine = apc_routine;
    r->File = file;
    ObReferenceObject(file);
    r->ApcContext = apc_context;
    r->Iosb = iosb;
    *status = STATUS_SUCCESS;
    return r;
}

static void free_request(AFD_REQUEST *r)
{
    if (r->Event)
        ObDereferenceObject(r->Event);
    if (r->Accept)
        ObDereferenceObject(r->Accept);
    ObDereferenceObject(r->File);
    ObDereferenceObject(r->Thread);
    ObDereferenceObject(r->Process);
    ExFreePool(r);
}

/* status block, event, then apc or completion port. like windows, an error that ended the request
   before it went pending skips the last step. */
static void finish_request(AFD_REQUEST *r)
{
    IopCountBytes(r->Process, r->CountKind, r->Status, r->Information);
    if (r->Status != STATUS_PENDING)
        r->CountKind = 0;
    if (r->Iosb) {
        ULONG64 image[2];
        PVOID address;
        ULONG length = IopIosbImage(r->Iosb, r->Status, r->Information, &address, image);
        attach_copy(r->Process, address, image, length, TRUE);
    }
    if (r->Event)
        KeSetEvent(r->Event, IO_NO_INCREMENT, FALSE);
    IopSignalFile(r->File);
    if (r->Pending || !NT_ERROR(r->Status)) {
        if (r->ApcRoutine)
            IopQueueCompletionApc(r->Thread, r->ApcRoutine, r->ApcContext, r->Iosb);
        else
            IopPostCompletion(r->File, r->ApcContext, r->Status, r->Information, !r->Pending);
    }
}

static void complete_sync(PFILE_OBJECT file, PKEVENT ev, PVOID apc_routine, PVOID apc_context, PIO_STATUS_BLOCK iosb,
                          ULONG count_kind, BOOLEAN pending, NTSTATUS status, ULONG_PTR information)
{
    PEPROCESS process = PsCurrentProcess();
    IopCountBytes(process, count_kind, status, information);
    if (iosb) {
        ULONG64 image[2];
        PVOID address;
        ULONG length = IopIosbImage(iosb, status, information, &address, image);
        attach_copy(process, address, image, length, TRUE);
    }
    if (ev) {
        KeSetEvent(ev, IO_NO_INCREMENT, FALSE);
        ObDereferenceObject(ev);
    }
    IopSignalFile(file);
    if (pending || !NT_ERROR(status)) {
        if (apc_routine)
            IopQueueCompletionApc(PsCurrentThread(), apc_routine, apc_context, iosb);
        else
            IopPostCompletion(file, apc_context, status, information, !pending);
    }
}

static void complete_request(AFD_REQUEST *r)
{
    if (r->Pending && r->Accept) {
        AFD_SOCKET *target = r->Accept->FsContext;
        if (target)
            target->PendingAccept = nullptr;
    }
    finish_request(r);
    free_request(r);
}

static NTSTATUS immediate(AFD_REQUEST *r, NTSTATUS status, ULONG_PTR information)
{
    r->Status = status;
    r->Information = information;
    complete_request(r);
    return status;
}

static ULONG done(AFD_REQUEST *r, NTSTATUS status, ULONG_PTR information)
{
    r->Status = status;
    r->Information = information;
    return AFD_DONE;
}

static void fail_list(LIST_ENTRY *list, NTSTATUS status)
{
    while (!IsListEmpty(list)) {
        AFD_REQUEST *r = CONTAINING_RECORD(RemoveHeadList(list), AFD_REQUEST, Links);
        r->Status = status;
        r->Information = 0;
        complete_request(r);
    }
}

/* between the bounce buffer and the request's buffers, from a byte offset. */
static NTSTATUS move_data(AFD_REQUEST *r, ULONG offset, PUCHAR data, ULONG length, BOOLEAN to_user)
{
    for (ULONG i = 0; i < r->Count && length; i++) {
        ULONG len = r->Buffers[i].Length;
        if (offset >= len) {
            offset -= len;
            continue;
        }
        ULONG n = len - offset < length ? len - offset : length;
        PUCHAR user = (PUCHAR)(ULONG_PTR)r->Buffers[i].Data + offset;
        NTSTATUS status = to_user ? attach_copy(r->Process, user, data, n, TRUE)
                                  : attach_copy(r->Process, data, user, n, FALSE);
        if (!NT_SUCCESS(status))
            return status;
        data += n;
        length -= n;
        offset = 0;
    }
    return STATUS_SUCCESS;
}

static ULONG address_size(const MIME_AFD_ADDRESS *a)
{
    return a->Family == 23 ? 28 : 16;
}

/* ------------------------------------------------------------ the socket state */

static AFD_SOCKET *find_host(ULONG id)
{
    for (PLIST_ENTRY e = g_sockets.Flink; e != &g_sockets; e = e->Flink) {
        AFD_SOCKET *s = CONTAINING_RECORD(e, AFD_SOCKET, Links);
        if (s->Host == id)
            return s;
    }
    return nullptr;
}

static ULONG64 now(void)
{
    return KeQueryInterruptTime();
}

static void connect_done(AFD_SOCKET *s, LONG error)
{
    s->ConnectReport = TRUE;
    s->ConnectError = error;
    if (error) {
        s->State = MIME_AFD_STATE_OPEN;
        s->ConnectFailed = TRUE;
        s->SoError = error;
        fail_list(&s->Connects, MimeAfdStatus(error));
        return;
    }
    s->State = MIME_AFD_STATE_CONNECTED;
    s->ConnectTime = now();
    /* ConnectEx data goes out first, as a send that reports the connect. */
    while (!IsListEmpty(&s->Connects)) {
        AFD_REQUEST *r = CONTAINING_RECORD(RemoveTailList(&s->Connects), AFD_REQUEST, Links);
        if (r->Total) {
            r->Kind = AFD_SEND;
            InsertHeadList(&s->Senders, &r->Links);
        } else {
            r->Status = STATUS_SUCCESS;
            r->Information = 0;
            complete_request(r);
        }
    }
}

/* reading the host socket's error clears it there. */
static void observe(AFD_SOCKET *s, ULONG revents, LONG error)
{
    if (revents & MIME_NET_INVALID)
        return;
    if (s->State == MIME_AFD_STATE_CONNECTING) {
        if (revents & MIME_NET_ERROR)
            connect_done(s, error);
        else if ((revents & MIME_NET_WRITE) && (!(revents & MIME_NET_HUP) || (revents & MIME_NET_RDHUP)))
            connect_done(s, 0);
        else if (revents & MIME_NET_HUP)
            connect_done(s, WSAECONNREFUSED);
        if (s->State != MIME_AFD_STATE_CONNECTED)
            return;
    }
    if (s->Type == SOCK_STREAM && s->State == MIME_AFD_STATE_CONNECTED) {
        if ((revents & MIME_NET_ERROR) && !s->Broken) {
            s->Broken = TRUE;
            s->BrokenError = error;
            s->SoError = error;
        }
        if (!s->ShutRead) {
            if (revents & MIME_NET_HUP)
                s->Hup = TRUE;
            if (revents & (MIME_NET_RDHUP | MIME_NET_HUP))
                s->PeerClosed = TRUE;
        }
    } else if ((revents & MIME_NET_ERROR) && (s->UdpConnReset || error != WSAECONNRESET)) {
        s->SoError = error;
    }
}

/* the WSAEventSelect conditions that hold, with their errors. */
static ULONG conditions(AFD_SOCKET *s, ULONG revents, LONG *errors)
{
    ULONG c = 0;
    if (s->Type == SOCK_STREAM) {
        if (s->State == MIME_AFD_STATE_LISTENING && (revents & MIME_NET_READ))
            c |= FD_ACCEPT;
        if (s->State == MIME_AFD_STATE_CONNECTED) {
            if ((revents & MIME_NET_READ) && !s->ShutRead)
                c |= FD_READ;
            if (revents & MIME_NET_OOB)
                c |= FD_OOB;
            if ((revents & MIME_NET_WRITE) && !s->ShutWrite && !s->Broken)
                c |= FD_WRITE;
            if (s->PeerClosed || s->Hup || s->Broken) {
                c |= FD_CLOSE;
                errors[FD_CLOSE_BIT] = s->Broken ? s->BrokenError : 0;
            }
        }
        if (s->ConnectReport) {
            c |= FD_CONNECT;
            errors[FD_CONNECT_BIT] = s->ConnectError;
        }
    } else {
        if ((revents & MIME_NET_READ) || s->SoError)
            c |= FD_READ;
        if (revents & MIME_NET_WRITE)
            c |= FD_WRITE;
    }
    return c;
}

static void signal_select(AFD_SOCKET *s, ULONG revents)
{
    if (!s->SelectMask || !s->SelectEvent)
        return;
    LONG errors[10] = {};
    ULONG fire = conditions(s, revents, errors) & s->SelectMask & s->Enabled;
    if (s->CloseReported)
        fire &= ~FD_CLOSE;
    if (!fire)
        return;
    s->Enabled &= ~fire;
    if (fire & FD_CONNECT)
        s->ConnectReport = FALSE;
    if (fire & FD_CLOSE)
        s->CloseReported = TRUE;
    s->Recorded |= fire;
    for (int i = 0; i < 10; i++) {
        if (fire & (1u << i))
            s->Errors[i] = errors[i];
    }
    KeSetEvent(s->SelectEvent, IO_NO_INCREMENT, FALSE);
}

/* host poll statistics by socket type and events asked and found. */
static struct {
    ULONG Key;
    ULONG64 Count;
} g_poll_kinds[16];

static void count_poll(ULONG type, ULONG events, BOOLEAN arm, ULONG revents)
{
    ULONG key = 1 | type << 1 | (events & 7) << 4 | (arm ? 1u << 8 : 0) | (revents & 31) << 9;
    for (int i = 0; i < 16; i++) {
        if (g_poll_kinds[i].Key == key || !g_poll_kinds[i].Key) {
            g_poll_kinds[i].Key = key;
            g_poll_kinds[i].Count++;
            return;
        }
    }
}

/* asks the host what the socket is ready for; arm also watches the requested events. */
static ULONG poll_socket(AFD_SOCKET *s, ULONG events, BOOLEAN arm)
{
    g_poll.socket = s->Host;
    g_poll.events = (uint16_t)events;
    g_poll.revents = 0;
    g_poll.error = 0;
    ULONG64 ready;
    if (host(MIME_HC_NET_POLL, pa(&g_poll), 1, arm, 0, 0, &ready))
        return MIME_NET_INVALID;
    ULONG revents = g_poll.revents;
    s->Polls++;
    count_poll(s->Type, events, arm, revents);
    s->PollEvents = events | (arm ? 0x100 : 0);
    s->PollRevents = revents;
    observe(s, revents, g_poll.error);
    signal_select(s, revents);
    return revents;
}

/* the most polled sockets since the last dump, with what they asked and got, for the lock statistics. */
void AfdDumpStats(void)
{
    LARGE_INTEGER none = {};
    if (KeWaitForSingleObject(&g_lock, Executive, KernelMode, FALSE, &none) != STATUS_SUCCESS)
        return;
    for (int round = 0; round < 4; round++) {
        AFD_SOCKET *best = nullptr;
        for (PLIST_ENTRY e = g_sockets.Flink; e != &g_sockets; e = e->Flink) {
            AFD_SOCKET *s = CONTAINING_RECORD(e, AFD_SOCKET, Links);
            if (s->Polls > (best ? best->Polls : 100))
                best = s;
        }
        if (!best)
            break;
        KiLogPrintf("afd socket %u of process %u (type %u state %u): %llu polls, last asked %x got %x, requests %c%c%c%c, "
                    "hup %u broken %u closed %u select %x enabled %x",
                    best->Host, best->ProcessId, best->Type, best->State, best->Polls, best->PollEvents, best->PollRevents,
                    IsListEmpty(&best->Receivers) ? '-' : 'R', IsListEmpty(&best->Senders) ? '-' : 'S',
                    IsListEmpty(&best->Connects) ? '-' : 'C', IsListEmpty(&best->Accepters) ? '-' : 'A', best->Hup,
                    best->Broken, best->Closed, best->SelectMask, best->Enabled);
        best->Polls = 0;
    }
    for (PLIST_ENTRY e = g_sockets.Flink; e != &g_sockets; e = e->Flink)
        CONTAINING_RECORD(e, AFD_SOCKET, Links)->Polls = 0;

    for (int i = 0; i < 16; i++) {
        ULONG k = g_poll_kinds[i].Key;
        if (g_poll_kinds[i].Count > 100)
            KiLogPrintf("afd polls: %llu of type %u asking %x%s found %x", g_poll_kinds[i].Count, (k >> 1) & 7,
                        (k >> 4) & 7, (k >> 8) & 1 ? " arming" : "", (k >> 9) & 31);
        g_poll_kinds[i].Key = 0;
        g_poll_kinds[i].Count = 0;
    }
    unlock();
}

/* ------------------------------------------------------------ operations */

/* a WSACMSGHDR: the length, the level and the type, the data aligned to a pointer, the padding zeroed. */
static ULONG put_record(PUCHAR out, ULONG at, BOOLEAN narrow, INT level, INT type, const void *data, ULONG size)
{
    ULONG header = narrow ? 12 : 16, align = narrow ? 4 : 8;
    ULONG length = header + size, space = (length + align - 1) & ~(align - 1);
    memset(out + at, 0, space);
    ULONG64 wide = length;
    memcpy(out + at, narrow ? (const void *)&length : &wide, narrow ? sizeof(length) : sizeof(wide));
    memcpy(out + at + header - 8, &level, sizeof(level));
    memcpy(out + at + header - 4, &type, sizeof(type));
    memcpy(out + at + header, data, size);
    return at + space;
}

/*
 * the control data of WSARecvMsg, measured on windows 11 26100: a record for each receive option the socket asked
 * of the datagram's family, packet information, ecn, hop limit then type of service, each value an INT. what does
 * not fit is cut, at the byte for a 64-bit program and for a 32-bit one after the last header or value that fits
 * whole, the length is what all of it takes and MSG_CTRUNC tells, and the receive fails with WSAEMSGSIZE though the
 * datagram is taken.
 */
static NTSTATUS write_control(AFD_REQUEST *r, const MimeNetRecvInfo *info)
{
    /* Up to a 40-byte packet info record and three 24-byte scalar records. */
    UCHAR out[40 + 3 * 24];
    ULONG at = 0;
    BOOLEAN v6 = (info->present & MIME_NET_RECV_V6) != 0;
    INT level = v6 ? 41 : 0;
    if (info->present & MIME_NET_RECV_PKTINFO) {
        UCHAR p[20];
        ULONG addr = v6 ? 16 : 4;
        memcpy(p, info->to, addr);
        memcpy(p + addr, &info->ifindex, sizeof(info->ifindex));
        at = put_record(out, at, r->Narrow, level, 19, p, addr + 4);
    }
    if (info->present & MIME_NET_RECV_ECN) {
        INT v = info->tos & 3;
        at = put_record(out, at, r->Narrow, level, 50, &v, sizeof(v));
    }
    if (info->present & MIME_NET_RECV_TTL) {
        INT v = info->ttl;
        at = put_record(out, at, r->Narrow, level, v6 ? 21 : 4, &v, sizeof(v));
    }
    if (info->present & MIME_NET_RECV_TOS) {
        INT v = info->tos;
        at = put_record(out, at, r->Narrow, level, v6 ? 39 : 3, &v, sizeof(v));
    }
    ULONG flags = (info->present & MIME_NET_RECV_TRUNC) ? MSG_TRUNC : 0;
    if (at > r->ControlCapacity || (info->present & MIME_NET_RECV_CTRUNC))
        flags |= MSG_CTRUNC;
    ULONG copy = at < r->ControlCapacity ? at : r->ControlCapacity;
    if (copy < at && r->Narrow) {
        /* The x86 records here all have a 12-byte header and a payload sized in multiples of 4. */
        ULONG whole = 0;
        while (copy - whole >= 12) {
            ULONG length;
            memcpy(&length, out + whole, sizeof(length));
            if (length > copy - whole) {
                whole += 12;
                break;
            }
            whole += length;
        }
        copy = whole;
    }
    NTSTATUS status = copy ? attach_copy(r->Process, r->Control, out, copy, TRUE) : STATUS_SUCCESS;
    if (NT_SUCCESS(status))
        status = attach_copy(r->Process, r->ControlLength, &at, sizeof(at), TRUE);
    if (NT_SUCCESS(status))
        status = attach_copy(r->Process, r->MessageFlags, &flags, sizeof(flags), TRUE);
    return NT_SUCCESS(status) && flags ? STATUS_BUFFER_OVERFLOW : status;
}

static ULONG try_recv(AFD_SOCKET *s, AFD_REQUEST *r)
{
    BOOLEAN stream = s->Type == SOCK_STREAM;
    BOOLEAN want_control = r->ControlLength && !stream;
    for (;;) {
        if (stream && s->Broken)
            return done(r, MimeAfdStatus(s->BrokenError), 0);
        if (!stream && s->SoError) {
            LONG error = s->SoError;
            s->SoError = 0;
            return done(r, MimeAfdStatus(error), 0);
        }
        if (!r->Total && !want_control) {
            /* a zero byte receive completes once the socket is readable. */
            ULONG rev = poll_socket(s, 0, FALSE);
            if (stream && s->Broken)
                return done(r, MimeAfdStatus(s->BrokenError), 0);
            if (!(rev & (MIME_NET_READ | MIME_NET_HUP | MIME_NET_ERROR)) && !s->Hup)
                return AFD_BLOCKED;
            return done(r, STATUS_SUCCESS, 0);
        }
        ULONG left = stream ? r->Total - r->Transferred : r->Total;
        ULONG chunk = left < AFD_CHUNK ? left : AFD_CHUNK;
        BOOLEAN want_from = r->From != nullptr;
        ULONG64 got = 0;
        LONG e = host6(MIME_HC_NET_RECV, s->Host, pa(g_bounce), chunk, r->Flags & (MSG_OOB | MSG_PEEK),
                       want_from ? pa(&g_addr) : 0, want_control ? pa(&g_info) : 0, &got);
        NTSTATUS status = STATUS_SUCCESS;
        if (e == WSAEWOULDBLOCK) {
            if (r->Flags & MSG_OOB) {
                poll_socket(s, 0, FALSE);
                if (s->Broken)
                    return done(r, MimeAfdStatus(s->BrokenError), 0);
                if (s->PeerClosed || s->Hup)
                    return done(r, STATUS_SUCCESS, 0);
            }
            return AFD_BLOCKED;
        }
        if (e == WSAEMSGSIZE && !stream && !want_control) {
            got = chunk;
            status = STATUS_BUFFER_OVERFLOW;
        } else if (!stream && !s->UdpConnReset && e == 10054) {
            /* SIO_UDP_CONNRESET disabled: swallow ICMP port unreachable and keep reading. */
            continue;
        } else if (e) {
            if (stream && (e == WSAECONNRESET || e == WSAECONNABORTED)) {
                s->Broken = TRUE;
                s->BrokenError = e;
            }
            return done(r, MimeAfdStatus(e), r->Transferred);
        }
        if (got > chunk)
            return done(r, MimeAfdStatus(WSAEINVAL), r->Transferred);
        NTSTATUS copied = move_data(r, stream ? r->Transferred : 0, g_bounce, (ULONG)got, TRUE);
        if (!NT_SUCCESS(copied))
            return done(r, copied, 0);
        if (stream) {
            r->Transferred += (ULONG)got;
            if (!got && !s->ShutRead)
                s->Hup = s->PeerClosed = TRUE;
            if ((r->Flags & MSG_WAITALL) && !(r->Flags & MSG_PEEK) && got && r->Transferred < r->Total)
                continue;
        } else {
            r->Transferred = (ULONG)got;
        }
        if (want_control) {
            status = write_control(r, &g_info);
            if (NT_ERROR(status))
                return done(r, status, 0);
        }
        if (r->From && r->FromLength) {
            LONG size = (LONG)address_size(&g_addr);
            if (size <= r->FromCapacity) {
                attach_copy(r->Process, r->From, &g_addr, size, TRUE);
                attach_copy(r->Process, r->FromLength, &size, sizeof(size), TRUE);
            }
        }
        return done(r, status, r->Transferred);
    }
}

static ULONG try_send(AFD_SOCKET *s, AFD_REQUEST *r)
{
    BOOLEAN stream = s->Type == SOCK_STREAM;
    if (stream && s->Broken)
        return done(r, MimeAfdStatus(s->BrokenError), r->Transferred);
    if (!stream && r->Total > AFD_CHUNK)
        return done(r, MimeAfdStatus(WSAEMSGSIZE), 0);
    do {
        ULONG left = r->Total - r->Transferred;
        ULONG chunk = left < AFD_CHUNK ? left : AFD_CHUNK;
        NTSTATUS copied = move_data(r, r->Transferred, g_bounce, chunk, FALSE);
        if (!NT_SUCCESS(copied))
            return done(r, copied, r->Transferred);
        if (r->HasTo)
            g_addr = r->To;
        ULONG64 sent = 0;
        LONG e;
        for (int attempt = 0;; attempt++) {
            e = host(MIME_HC_NET_SEND, s->Host, pa(g_bounce), chunk, r->Flags & (MSG_OOB | MSG_DONTROUTE),
                     r->HasTo ? pa(&g_addr) : 0, &sent);
            if (stream || e != WSAECONNREFUSED)
                break;
            if (s->UdpConnReset || attempt) {
                e = WSAECONNRESET;
                break;
            }
        }
        if (e == WSAEWOULDBLOCK) {
            s->Enabled |= FD_WRITE;
            return AFD_BLOCKED;
        }
        if (e)
            return done(r, MimeAfdStatus(e), r->Transferred);
        s->Bound = TRUE;
        if (!stream)
            return done(r, STATUS_SUCCESS, sent);
        r->Transferred += (ULONG)sent;
    } while (r->Transferred < r->Total);
    return done(r, STATUS_SUCCESS, r->Transferred);
}

static ULONG try_accept(AFD_SOCKET *s, AFD_REQUEST *r)
{
    AFD_SOCKET *t = r->Accept->FsContext;
    if (!t || t->Closed)
        return done(r, STATUS_AFD_CANCELLED, 0);
    for (;;) {
        ULONG64 id = 0;
        LONG e = host(MIME_HC_NET_ACCEPT, s->Host, pa(&g_addr), 0, 0, 0, &id);
        if (e == WSAEWOULDBLOCK)
            return AFD_BLOCKED;
        /* like windows, a connection reset before it was accepted is skipped. */
        if (e == WSAECONNABORTED || e == 10054)
            continue;
        if (e)
            return done(r, MimeAfdStatus(e), 0);
        MIME_AFD_ADDRESS remote = g_addr;
        if (t->Host)
            host(MIME_HC_NET_CLOSE, t->Host, 0, 0, 0, 0, nullptr);
        t->Host = (ULONG)id;
        t->Family = s->Family;
        t->Type = s->Type;
        t->Protocol = s->Protocol;
        t->State = MIME_AFD_STATE_CONNECTED;
        t->Bound = TRUE;
        t->PeerClosed = FALSE;
        t->ConnectTime = now();
        if (r->AcceptAddresses) {
            MIME_AFD_ADDRESS both[2];
            memset(both, 0, sizeof(both));
            if (!r->AcceptRemoteOnly && !host(MIME_HC_NET_NAME, t->Host, 0, pa(&g_addr), 0, 0, nullptr))
                both[0] = g_addr;
            both[1] = remote;
            attach_copy(r->Process, r->AcceptAddresses, both, sizeof(both), TRUE);
        }
        if (!r->Total)
            return done(r, STATUS_SUCCESS, 0);
        /* AcceptEx data: the request waits on the new connection for its first bytes. */
        r->Kind = AFD_RECV;
        InsertTailList(&t->Receivers, &r->Links);
        return AFD_MOVED;
    }
}

static ULONG try_request(AFD_SOCKET *s, AFD_REQUEST *r)
{
    switch (r->Kind) {
    case AFD_RECV:
        return try_recv(s, r);
    case AFD_SEND:
        return try_send(s, r);
    case AFD_ACCEPT:
        return try_accept(s, r);
    }
    return AFD_BLOCKED;
}

static BOOLEAN run_list(AFD_SOCKET *s, LIST_ENTRY *list, AFD_SOCKET **moved)
{
    BOOLEAN progress = FALSE;
    while (!IsListEmpty(list)) {
        AFD_REQUEST *r = CONTAINING_RECORD(RemoveHeadList(list), AFD_REQUEST, Links);
        ULONG result = try_request(s, r);
        if (result == AFD_BLOCKED) {
            InsertHeadList(list, &r->Links);
            break;
        }
        progress = TRUE;
        if (result == AFD_DONE)
            complete_request(r);
        else if (moved) {
            *moved = r->Accept->FsContext;
            break;
        }
    }
    return progress;
}

static ULONG disconnect_interest(const AFD_SOCKET *s, ULONG revents)
{
    if (s->Type != SOCK_STREAM || s->State != MIME_AFD_STATE_CONNECTED ||
        s->Hup || s->PeerClosed || s->Broken || s->ShutRead)
        return 0;
    /* The read filter also detects EOF on hosts without RDHUP, but would spin while unread data waits. */
    return MIME_NET_RDHUP | ((revents & MIME_NET_READ) ? 0 : MIME_NET_READ);
}

/* Unread data must not keep waking a waiter for a disconnect. */
static ULONG close_interest(ULONG revents)
{
    return (revents & MIME_NET_READ) ? MIME_NET_RDHUP : MIME_NET_READ | MIME_NET_RDHUP;
}

/* the host events that pending requests and the event selection wait for. */
static ULONG wants(AFD_SOCKET *s)
{
    ULONG w = native_interest(s);
    if (!IsListEmpty(&s->Receivers) || !IsListEmpty(&s->Accepters))
        w |= MIME_NET_READ;
    if (!IsListEmpty(&s->UrgentReceivers))
        w |= MIME_NET_OOB | close_interest(s->PollRevents);
    if (!IsListEmpty(&s->Senders) || s->State == MIME_AFD_STATE_CONNECTING)
        w |= MIME_NET_WRITE;
    ULONG sel = s->SelectEvent ? s->SelectMask & s->Enabled : 0;
    BOOLEAN ended = s->Hup || s->Broken || (s->Type == SOCK_STREAM && s->ShutRead);
    if ((sel & (FD_READ | FD_ACCEPT)) && !ended)
        w |= MIME_NET_READ;
    if ((sel & FD_OOB) && !ended && !s->PeerClosed && s->State == MIME_AFD_STATE_CONNECTED)
        w |= MIME_NET_OOB;
    if ((sel & FD_CLOSE) && !s->CloseReported)
        w |= disconnect_interest(s, s->PollRevents);
    if ((sel & FD_WRITE) && (s->State == MIME_AFD_STATE_CONNECTED || s->Type == SOCK_DGRAM))
        w |= MIME_NET_WRITE;
    return w;
}

/* retries the waiting requests until nothing moves, then arms the host watches. */
static void service(AFD_SOCKET *s)
{
    for (int round = 0; round < 16 && s->Host && !s->Closed; round++) {
        AFD_SOCKET *moved = nullptr;
        BOOLEAN progress = run_list(s, &s->Accepters, &moved);
        progress |= run_list(s, &s->UrgentReceivers, nullptr);
        progress |= run_list(s, &s->Receivers, nullptr);
        progress |= run_list(s, &s->Senders, nullptr);
        if (moved && moved != s)
            service(moved);
        BOOLEAN connecting = s->State == MIME_AFD_STATE_CONNECTING;
        ULONG want = wants(s);
        if (!want && !(s->SelectEvent && s->SelectMask))
            return;
        ULONG rev = poll_socket(s, want, FALSE);
        if (connecting && s->State != MIME_AFD_STATE_CONNECTING)
            progress = TRUE;
        if (!progress && round)
            break;
        BOOLEAN ready = (want & rev) || (want && (rev & MIME_NET_ERROR)) ||
                        ((want & (MIME_NET_READ | MIME_NET_RDHUP)) && (rev & MIME_NET_HUP));
        if (!ready && !progress)
            break;
    }
    ULONG want = wants(s);
    if (want && s->Host && !s->Closed)
        poll_socket(s, want, TRUE);
}

static void wake_pollers(void)
{
    for (PLIST_ENTRY e = g_pollers.Flink; e != &g_pollers; e = e->Flink)
        KeSetEvent(&CONTAINING_RECORD(e, AFD_POLLER, Links)->Wake, IO_NO_INCREMENT, FALSE);
}

/* native afd polls keep their socket references until completion, including after the last handle closes. */
static ULONG native_interest(AFD_SOCKET *socket)
{
    ULONG interest = 0;
    for (PLIST_ENTRY link = g_native_polls.Flink; link != &g_native_polls; link = link->Flink) {
        AFD_NATIVE_POLL *poll = CONTAINING_RECORD(link, AFD_NATIVE_POLL, Links);
        for (ULONG i = 0; i < poll->Count; ++i) {
            AFD_NATIVE_ENTRY *entry = &poll->Entries[i];
            if (entry->File->FsContext != socket)
                continue;
            if ((entry->Events & (AFD_POLL_RECEIVE | AFD_POLL_ACCEPT)) &&
                !socket->Hup && !socket->Broken && (socket->Type != SOCK_STREAM || !socket->ShutRead))
                interest |= MIME_NET_READ;
            if (entry->Events & (AFD_POLL_DISCONNECT | AFD_POLL_ABORT))
                interest |= disconnect_interest(socket, socket->PollRevents);
            if (entry->Events & AFD_POLL_RECEIVE_EXPEDITED)
                interest |= MIME_NET_OOB;
            if ((entry->Events & AFD_POLL_ABORT) && socket->Type == SOCK_STREAM &&
                socket->State == MIME_AFD_STATE_CONNECTED && !socket->Broken)
                interest |= MIME_NET_ERROR;
            /*
             * a connect ends when the socket turns writable, so its events watch for writing only while one runs:
             * async libraries ask for AFD_POLL_CONNECT_FAIL on every poll, and a connected socket is always writable.
             */
            if ((entry->Events & AFD_POLL_SEND) ||
                ((entry->Events & (AFD_POLL_CONNECT | AFD_POLL_CONNECT_FAIL)) && socket->State == MIME_AFD_STATE_CONNECTING))
                interest |= MIME_NET_WRITE;
        }
    }
    return interest;
}

static void free_native_poll(AFD_NATIVE_POLL *poll)
{
    for (ULONG i = 0; i < poll->Count; ++i)
        if (poll->Entries[i].File)
            ObDereferenceObject(poll->Entries[i].File);
    ExFreePool(poll->Image);
    ExFreePool(poll);
}

static ULONG native_events(AFD_SOCKET *socket, ULONG wanted, NTSTATUS *status)
{
    *status = STATUS_SUCCESS;
    if (socket->Closed)
        return AFD_POLL_LOCAL_CLOSE;
    ULONG interest = 0, events = 0;
    if (wanted & (AFD_POLL_RECEIVE | AFD_POLL_ACCEPT))
        interest |= MIME_NET_READ;
    if (wanted & (AFD_POLL_DISCONNECT | AFD_POLL_ABORT))
        interest |= disconnect_interest(socket, socket->PollRevents);
    if (wanted & AFD_POLL_RECEIVE_EXPEDITED)
        interest |= MIME_NET_OOB;
    if ((wanted & AFD_POLL_SEND) ||
        ((wanted & (AFD_POLL_CONNECT | AFD_POLL_CONNECT_FAIL)) && socket->State == MIME_AFD_STATE_CONNECTING))
        interest |= MIME_NET_WRITE;
    ULONG ready = poll_socket(socket, interest, FALSE);
    if (socket->Type == SOCK_DGRAM || socket->State == MIME_AFD_STATE_CONNECTED) {
        if (((ready & MIME_NET_READ) && (socket->Type != SOCK_STREAM || !socket->ShutRead)) ||
            (socket->Type == SOCK_DGRAM && socket->SoError))
            events |= AFD_POLL_RECEIVE;
        if (ready & MIME_NET_OOB)
            events |= AFD_POLL_RECEIVE_EXPEDITED;
        if ((ready & MIME_NET_WRITE) && !socket->ShutWrite && !socket->Broken)
            events |= AFD_POLL_SEND;
    }
    if (socket->State == MIME_AFD_STATE_CONNECTED)
        events |= AFD_POLL_CONNECT;
    if (socket->State == MIME_AFD_STATE_LISTENING && (ready & MIME_NET_READ))
        events |= AFD_POLL_ACCEPT;
    if (socket->Hup || socket->PeerClosed || socket->ShutRead)
        events |= AFD_POLL_DISCONNECT;
    if (socket->Broken)
        events |= AFD_POLL_ABORT;
    if (socket->ConnectFailed) {
        events |= AFD_POLL_CONNECT_FAIL;
        if (wanted & AFD_POLL_CONNECT_FAIL)
            *status = MimeAfdStatus(socket->ConnectError);
    }
    return events & wanted;
}

static ULONG collect_native_poll(AFD_NATIVE_POLL *poll)
{
    ULONG count = 0;
    for (ULONG i = 0; i < poll->Count; ++i) {
        AFD_NATIVE_ENTRY *entry = &poll->Entries[i];
        NTSTATUS status;
        ULONG events = native_events(entry->File->FsContext, entry->Events, &status);
        if (!events)
            continue;
        PUCHAR out = poll->Image + 16 + count * (poll->PointerSize + 8);
        memcpy(out, &entry->Handle, poll->PointerSize);
        memcpy(out + poll->PointerSize, &events, 4);
        memcpy(out + poll->PointerSize + 4, &status, 4);
        ++count;
    }
    memcpy(poll->Image + 8, &count, 4);
    return count;
}

static NTSTATUS finish_native_poll(AFD_NATIVE_POLL *poll, NTSTATUS status, ULONG count)
{
    AFD_REQUEST *request = poll->Request;
    ULONG size = 16 + count * (poll->PointerSize + 8);
    if (NT_SUCCESS(status)) {
        NTSTATUS copied = attach_copy(request->Process, poll->Output, poll->Image, size, TRUE);
        if (!NT_SUCCESS(copied))
            status = copied;
    }
    free_native_poll(poll);
    return immediate(request, status, NT_SUCCESS(status) ? size : 0);
}

static void service_native_polls(void)
{
    PLIST_ENTRY link = g_native_polls.Flink;
    while (link != &g_native_polls) {
        AFD_NATIVE_POLL *poll = CONTAINING_RECORD(link, AFD_NATIVE_POLL, Links);
        link = link->Flink;
        ULONG count = collect_native_poll(poll);
        if (!count && (poll->Deadline == (~0ull) || poll->Deadline > now()))
            continue;
        RemoveEntryList(&poll->Links);
        finish_native_poll(poll, count ? STATUS_SUCCESS : STATUS_TIMEOUT, count);
    }
}

static BOOLEAN native_poll_timeout(LARGE_INTEGER *timeout)
{
    ULONG64 deadline = (~0ull);
    for (PLIST_ENTRY link = g_native_polls.Flink; link != &g_native_polls; link = link->Flink) {
        AFD_NATIVE_POLL *poll = CONTAINING_RECORD(link, AFD_NATIVE_POLL, Links);
        if (poll->Deadline < deadline)
            deadline = poll->Deadline;
    }
    if (deadline == (~0ull))
        return FALSE;
    ULONG64 current = now();
    ULONG64 remaining = deadline <= current ? 0 : deadline - current;
    if (remaining > 0x7fffffffffffffffull)
        remaining = 0x7fffffffffffffffull;
    timeout->QuadPart = -(LONGLONG)remaining;
    return TRUE;
}

static BOOLEAN cancel_native_polls(PFILE_OBJECT file, PETHREAD thread, PVOID iosb, BOOLEAN cleanup)
{
    BOOLEAN found = FALSE;
    PLIST_ENTRY link = g_native_polls.Flink;
    while (link != &g_native_polls) {
        AFD_NATIVE_POLL *poll = CONTAINING_RECORD(link, AFD_NATIVE_POLL, Links);
        link = link->Flink;
        AFD_REQUEST *request = poll->Request;
        if (request->File != file || (!cleanup && request->Process != PsCurrentProcess()) ||
            (thread && request->Thread != thread) ||
            (iosb && ((ULONG_PTR)request->Iosb & ~(ULONG_PTR)1) != (ULONG_PTR)iosb))
            continue;
        RemoveEntryList(&poll->Links);
        finish_native_poll(poll, STATUS_CANCELLED, 0);
        found = TRUE;
    }
    return found;
}

static NTSTATUS native_poll(PFILE_OBJECT file, HANDLE event, PVOID apc, PVOID context, PIO_STATUS_BLOCK iosb,
                            PVOID input, ULONG in_len, PVOID output, ULONG out_len)
{
    UCHAR header[16];
    if (in_len < sizeof(header) || out_len < in_len)
        return STATUS_INVALID_PARAMETER;
    NTSTATUS status = KiCopyFromUser(header, input, sizeof(header));
    if (!NT_SUCCESS(status))
        return status;
    LONGLONG timeout;
    ULONG count;
    memcpy(&timeout, header, 8);
    memcpy(&count, header + 8, 4);
    ULONG pointer_size = PsCurrentProcess()->Machine == IMAGE_FILE_MACHINE_I386 ? 4 : 8;
    ULONG entry_size = pointer_size + 8;
    if (!count || count > AFD_MAX_POLL || count > (in_len - 16) / entry_size ||
        (header[12] && ((ULONG64)timeout >> 32) != 0x7fffffff))
        return STATUS_INVALID_PARAMETER;
    AFD_REQUEST *request = new_request(file, AFD_RECV, 0, event, apc, context, iosb, &status);
    if (!request)
        return status;
    AFD_NATIVE_POLL *poll = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*poll) + count * sizeof(*poll->Entries),
                                          KI_TAG('A', 'f', 'd', 'N'));
    if (!poll)
        return immediate(request, STATUS_INSUFFICIENT_RESOURCES, 0);
    memset(poll, 0, sizeof(*poll) + count * sizeof(*poll->Entries));
    poll->Request = request;
    poll->Count = count;
    poll->PointerSize = pointer_size;
    poll->Output = output;
    poll->Unique = header[12] != 0;
    poll->Image = ExAllocatePool2(POOL_FLAG_NON_PAGED, 16 + count * entry_size, KI_TAG('A', 'f', 'd', 'N'));
    if (!poll->Image) {
        ExFreePool(poll);
        return immediate(request, STATUS_INSUFFICIENT_RESOURCES, 0);
    }
    status = KiCopyFromUser(poll->Image, input, 16 + count * entry_size);
    for (ULONG i = 0; NT_SUCCESS(status) && i < count; ++i) {
        PUCHAR in = poll->Image + 16 + i * entry_size;
        AFD_NATIVE_ENTRY *entry = &poll->Entries[i];
        memcpy(&entry->Handle, in, pointer_size);
        memcpy(&entry->Events, in + pointer_size, 4);
        status = ObReferenceHandle((HANDLE)(ULONG_PTR)entry->Handle, IoFileObjectTypeObject, KeGetPreviousMode(),
                                   (PVOID *)&entry->File, nullptr);
        if (NT_SUCCESS(status) && (entry->File->DeviceObject != g_device || !entry->File->FsContext))
            status = STATUS_OBJECT_TYPE_MISMATCH;
    }
    if (!NT_SUCCESS(status)) {
        free_native_poll(poll);
        return immediate(request, status, 0);
    }
    ULONG64 current = now();
    if (timeout == 0x7fffffffffffffffLL) {
        poll->Deadline = (~0ull);
    } else if (timeout < 0) {
        ULONG64 duration = 0 - (ULONG64)timeout;
        poll->Deadline = duration > (~0ull) - current ? (~0ull) : current + duration;
    } else {
        LARGE_INTEGER system_time;
        KeQuerySystemTime(&system_time);
        poll->Deadline = timeout <= system_time.QuadPart ? current : current + timeout - system_time.QuadPart;
    }
    lock();
    if (((AFD_SOCKET *)file->FsContext)->Closed) {
        unlock();
        free_native_poll(poll);
        return immediate(request, ((NTSTATUS)0xc0000128L), 0);
    }
    if (poll->Unique) {
        PLIST_ENTRY link = g_native_polls.Flink;
        while (link != &g_native_polls) {
            AFD_NATIVE_POLL *old = CONTAINING_RECORD(link, AFD_NATIVE_POLL, Links);
            link = link->Flink;
            BOOLEAN overlap = FALSE;
            if (old->Unique)
                for (ULONG i = 0; i < count; ++i)
                    for (ULONG j = 0; j < old->Count; ++j)
                        overlap |= poll->Entries[i].File == old->Entries[j].File;
            if (overlap) {
                RemoveEntryList(&old->Links);
                finish_native_poll(old, STATUS_SUCCESS, 0);
            }
        }
    }
    ULONG ready = collect_native_poll(poll);
    if (ready || !timeout) {
        status = finish_native_poll(poll, STATUS_SUCCESS, ready);
        unlock();
        return status;
    }
    request->Pending = TRUE;
    InsertTailList(&g_native_polls, &poll->Links);
    for (ULONG i = 0; i < count; ++i)
        service(poll->Entries[i].File->FsContext);
    KeSetEvent(&g_work, IO_NO_INCREMENT, FALSE);
    unlock();
    return STATUS_PENDING;
}

static void NTAPI worker(PVOID context)
{
    for (;;) {
        LARGE_INTEGER timeout;
        lock();
        service_native_polls();
        BOOLEAN finite = native_poll_timeout(&timeout);
        unlock();
        KeWaitForSingleObject(&g_work, Executive, KernelMode, FALSE, finite ? &timeout : nullptr);
        lock();
        for (;;) {
            ULONG64 n = 0;
            if (host(MIME_HC_NET_EVENTS, pa(g_events), AFD_EVENTS_BATCH, 0, 0, 0, &n) || !n)
                break;
            for (ULONG i = 0; i < n; i++) {
                ULONG id = g_events[i];
                if (id & MIME_NET_RESOLVED) {
                    for (PLIST_ENTRY e = g_resolvers.Flink; e != &g_resolvers; e = e->Flink) {
                        AFD_RESOLVER *w = CONTAINING_RECORD(e, AFD_RESOLVER, Links);
                        if (w->Id == (id & ~MIME_NET_RESOLVED)) {
                            w->Done = TRUE;
                            KeSetEvent(&w->Wake, IO_NO_INCREMENT, FALSE);
                        }
                    }
                    continue;
                }
                AFD_SOCKET *s = find_host(id);
                if (s)
                    service(s);
                else if (!HttpHostEvent(id))
                    NpfsHostEvent(id);
            }
            if (n < AFD_EVENTS_BATCH)
                break;
        }
        wake_pollers();
        unlock();
    }
}

/* interrupt level, from the session dpc. */
void AfdInterrupt(void)
{
    KeSetEvent(&g_work, IO_NO_INCREMENT, FALSE);
}

/* ------------------------------------------------------------ device controls */

static NTSTATUS capture(PVOID dst, PVOID src, ULONG length, ULONG in_len)
{
    if (in_len < length || !src)
        return STATUS_INVALID_PARAMETER;
    return KiCopyFromUser(dst, src, length);
}

static NTSTATUS check_address(const MIME_AFD_ADDRESS *a, const AFD_SOCKET *s)
{
    if (a->Family != 2 && a->Family != 23)
        return MimeAfdStatus(10047); /* WSAEAFNOSUPPORT */
    if (a->Family != (USHORT)s->Family)
        return MimeAfdStatus(10047);
    return STATUS_SUCCESS;
}

/* completes now when it can, otherwise queues it or fails a non blocking one. */
static NTSTATUS start_request(AFD_SOCKET *s, AFD_REQUEST *r, LIST_ENTRY *list, BOOLEAN may_pend)
{
    ULONG result = IsListEmpty(list) ? try_request(s, r) : AFD_BLOCKED;
    if (result == AFD_DONE) {
        if (s->SelectMask)
            service(s);
        unlock();
        return immediate(r, r->Status, r->Information);
    }
    if (result != AFD_MOVED && !may_pend) {
        service(s);
        unlock();
        /* a non blocking send tells what part went before the host blocked: the program sends the rest, not all again. */
        if (r->Kind == AFD_SEND && r->Transferred)
            return immediate(r, STATUS_SUCCESS, r->Transferred);
        return immediate(r, STATUS_AFD_WOULD_BLOCK, 0);
    }
    r->Pending = TRUE;
    AFD_SOCKET *target = r->Accept ? r->Accept->FsContext : nullptr;
    if (target)
        target->PendingAccept = r;
    if (result != AFD_MOVED)
        InsertTailList(list, &r->Links);
    service(s);
    if (result == AFD_MOVED)
        service(target);
    unlock();
    return STATUS_PENDING;
}

static NTSTATUS capture_buffers(AFD_REQUEST *r, ULONG64 buffers, BOOLEAN narrow_wsabuf)
{
    if (r->Count && !buffers)
        return STATUS_ACCESS_VIOLATION;
    NTSTATUS status;
    if (narrow_wsabuf) {
        for (ULONG i = 0; i < r->Count; i++) {
            ULONG pair[2];
            status = KiCopyFromUser(pair, (PVOID)(ULONG_PTR)(buffers + (ULONG64)i * sizeof(pair)), sizeof(pair));
            if (!NT_SUCCESS(status))
                return status;
            r->Buffers[i].Length = pair[0];
            r->Buffers[i].Pad = 0;
            r->Buffers[i].Data = pair[1];
        }
    } else {
        status = KiCopyFromUser(r->Buffers, (PVOID)(ULONG_PTR)buffers, r->Count * sizeof(MIME_AFD_BUFFER));
        if (!NT_SUCCESS(status))
            return status;
    }
    ULONG64 total = 0;
    for (ULONG i = 0; i < r->Count; i++)
        total += r->Buffers[i].Length;
    if (total > 0x7FFFFFFF)
        return STATUS_INVALID_PARAMETER;
    r->Total = (ULONG)total;
    return STATUS_SUCCESS;
}

static NTSTATUS transfer_captured(PFILE_OBJECT file, AFD_SOCKET *s, BOOLEAN send, HANDLE event, PVOID apc,
                                  PVOID context, PIO_STATUS_BLOCK iosb, const MIME_AFD_TRANSFER *t,
                                  BOOLEAN narrow_wsabuf)
{
    if (t->BufferCount > AFD_MAX_BUFFERS)
        return MimeAfdStatus(WSAENOBUFS);
    NTSTATUS status;
    AFD_REQUEST *r = new_request(file, send ? AFD_SEND : AFD_RECV, t->BufferCount, event, apc, context, iosb, &status);
    if (!r)
        return status;
    status = capture_buffers(r, t->Buffers, narrow_wsabuf);
    if (!NT_SUCCESS(status))
        return immediate(r, status, 0);
    r->Flags = t->Flags;
    /* like windows, a connected stream ignores the destination. */
    if (send && t->Address && s->Type == SOCK_DGRAM) {
        status = KiCopyFromUser(&r->To, (PVOID)(ULONG_PTR)t->Address, sizeof(r->To));
        if (!NT_SUCCESS(status))
            return immediate(r, status, 0);
        r->HasTo = TRUE;
    }
    if (!send && t->Address && t->AddressLength) {
        LONG capacity;
        status = KiCopyFromUser(&capacity, (PVOID)(ULONG_PTR)t->AddressLength, sizeof(capacity));
        if (!NT_SUCCESS(status))
            return immediate(r, status, 0);
        r->From = (PVOID)(ULONG_PTR)t->Address;
        r->FromLength = (PVOID)(ULONG_PTR)t->AddressLength;
        r->FromCapacity = capacity;
    }
    if (!send && t->ControlLength && s->Type == SOCK_DGRAM) {
        ULONG capacity;
        status = KiCopyFromUser(&capacity, (PVOID)(ULONG_PTR)t->ControlLength, sizeof(capacity));
        if (!NT_SUCCESS(status))
            return immediate(r, status, 0);
        if ((capacity && !t->Control) || !t->MessageFlags)
            return immediate(r, MimeAfdStatus(WSAEFAULT), 0);
        r->Control = (PVOID)(ULONG_PTR)t->Control;
        r->ControlLength = (PVOID)(ULONG_PTR)t->ControlLength;
        r->MessageFlags = (PVOID)(ULONG_PTR)t->MessageFlags;
        r->ControlCapacity = capacity;
        r->Narrow = PsCurrentProcess()->Machine == IMAGE_FILE_MACHINE_I386;
    }
    lock();
    if (!s->Host || s->Closed) {
        unlock();
        return immediate(r, MimeAfdStatus(WSAENOTSOCK), 0);
    }
    if (r->HasTo && s->Type == SOCK_DGRAM && !NT_SUCCESS(status = check_address(&r->To, s))) {
        unlock();
        return immediate(r, status, 0);
    }
    if (s->Type == SOCK_STREAM && s->State != MIME_AFD_STATE_CONNECTED) {
        unlock();
        return immediate(r, MimeAfdStatus(WSAENOTCONN), 0);
    }
    if (s->UdpDisconnected && !t->Address && (send || !(t->AfdFlags & MIME_AFD_RECV_FROM))) {
        unlock();
        return immediate(r, MimeAfdStatus(WSAENOTCONN), 0);
    }
    if (send ? s->ShutWrite : s->ShutRead) {
        unlock();
        return immediate(r, MimeAfdStatus(WSAESHUTDOWN), 0);
    }
    if (!send && s->Type == SOCK_DGRAM && !s->Bound) {
        unlock();
        return immediate(r, MimeAfdStatus(WSAEINVAL), 0);
    }
    if (!send && s->NonBlocking && (r->Flags & MSG_WAITALL)) {
        unlock();
        return immediate(r, MimeAfdStatus(WSAEOPNOTSUPP), 0);
    }
    LIST_ENTRY *queue = &s->Senders;
    if (!send) {
        BOOLEAN urgent = (r->Flags & MSG_OOB) != 0;
        s->Enabled |= urgent ? FD_OOB : FD_READ;
        queue = urgent ? &s->UrgentReceivers : &s->Receivers;
    }
    BOOLEAN may_pend = (t->AfdFlags & MIME_AFD_OVERLAPPED) || !s->NonBlocking;
    return start_request(s, r, queue, may_pend);
}

static NTSTATUS transfer(PFILE_OBJECT file, AFD_SOCKET *s, BOOLEAN send, HANDLE event, PVOID apc, PVOID context,
                         PIO_STATUS_BLOCK iosb, PVOID input, ULONG in_len)
{
    MIME_AFD_TRANSFER t;
    NTSTATUS status = capture(&t, input, sizeof(t), in_len);
    if (!NT_SUCCESS(status))
        return status;
    return transfer_captured(file, s, send, event, apc, context, iosb, &t, FALSE);
}

/* Native Windows AFD_RECV_INFO / AFD_RECV_DATAGRAM_INFO used directly by libuv's uv_wsarecv_workaround. */
static NTSTATUS native_recv(PFILE_OBJECT file, AFD_SOCKET *s, BOOLEAN datagram, HANDLE event, PVOID apc, PVOID context,
                            PIO_STATUS_BLOCK iosb, PVOID input, ULONG in_len)
{
    BOOLEAN narrow = PsCurrentProcess()->Machine == IMAGE_FILE_MACHINE_I386;
    ULONG need = narrow ? (datagram ? 24 : 16) : (datagram ? 40 : 24);
    UCHAR raw[40];
    NTSTATUS status = capture(raw, input, need, in_len);
    if (!NT_SUCCESS(status))
        return status;
    MIME_AFD_TRANSFER t;
    memset(&t, 0, sizeof(t));
    ULONG afd_flags = 0, tdi_flags = 0;
    if (narrow) {
        ULONG ptr = 0;
        memcpy(&ptr, raw + 0, 4);
        t.Buffers = ptr;
        memcpy(&t.BufferCount, raw + 4, 4);
        memcpy(&afd_flags, raw + 8, 4);
        memcpy(&tdi_flags, raw + 12, 4);
        if (datagram) {
            ULONG addr = 0, addrlen = 0;
            memcpy(&addr, raw + 16, 4);
            memcpy(&addrlen, raw + 20, 4);
            t.Address = addr;
            t.AddressLength = addrlen;
        }
    } else {
        memcpy(&t.Buffers, raw + 0, 8);
        memcpy(&t.BufferCount, raw + 8, 4);
        memcpy(&afd_flags, raw + 12, 4);
        memcpy(&tdi_flags, raw + 16, 4);
        if (datagram) {
            memcpy(&t.Address, raw + 24, 8);
            memcpy(&t.AddressLength, raw + 32, 8);
        }
    }
    if (tdi_flags & TDI_RECEIVE_PEEK)
        t.Flags |= MSG_PEEK;
    if (tdi_flags & TDI_RECEIVE_EXPEDITED)
        t.Flags |= MSG_OOB;
    if ((afd_flags & AFD_NATIVE_OVERLAPPED) || event || apc || context)
        t.AfdFlags |= MIME_AFD_OVERLAPPED;
    return transfer_captured(file, s, FALSE, event, apc, context, iosb, &t, narrow);
}

/*
 * measured on windows 11: a connect to the unspecified address, or a stream connect to port 0, fails at once with
 * WSAEADDRNOTAVAIL, a datagram one to port 0 of another address is accepted.
 */
static BOOLEAN unspecified(const MIME_AFD_ADDRESS *a)
{
    const UCHAR *bytes = a->Family == 2 ? a->Data + 2 : a->Data + 6;
    for (ULONG i = 0; i < (a->Family == 2 ? 4u : 16u); i++)
        if (bytes[i])
            return FALSE;
    return TRUE;
}

static BOOLEAN connect_address_unavailable(const MIME_AFD_ADDRESS *a, const AFD_SOCKET *s)
{
    static const UCHAR zero[16];
    USHORT port = (USHORT)(a->Data[0] << 8 | a->Data[1]);
    BOOLEAN unspecified = a->Family == 2 ? !memcmp(a->Data + 2, zero, 4) : !memcmp(a->Data + 6, zero, 16);
    return unspecified || (s->Type == SOCK_STREAM && !port);
}

/*
 * a connect that fails at once leaves the socket failed as windows does: select reports it in its except set, and
 * AFD polls report the failed connect, until the next connect. a select already waiting on the socket ends at once,
 * which programs use to wake the thread that waits.
 */
static NTSTATUS connect_failed_now(AFD_SOCKET *s, LONG error)
{
    s->ConnectFailed = TRUE;
    s->ConnectError = error;
    service_native_polls();
    wake_pollers();
    return MimeAfdStatus(error);
}

static NTSTATUS do_connect(PFILE_OBJECT file, AFD_SOCKET *s, HANDLE event, PVOID apc, PVOID context,
                           PIO_STATUS_BLOCK iosb, PVOID input, ULONG in_len)
{
    MIME_AFD_CONNECT c;
    NTSTATUS status = capture(&c, input, sizeof(c), in_len);
    if (!NT_SUCCESS(status))
        return status;
    AFD_REQUEST *r = new_request(file, AFD_CONNECT, c.Length ? 1 : 0, event, apc, context, iosb, &status);
    if (!r)
        return status;
    if (c.Length) {
        r->Buffers[0].Length = c.Length;
        r->Buffers[0].Data = c.Buffer;
        r->Total = c.Length;
    }
    lock();
    USHORT connect_port = (USHORT)(c.Address.Data[0] << 8 | c.Address.Data[1]);
    BOOLEAN dgram_disconnect = s->Type == SOCK_DGRAM &&
        (c.Address.Family == 0 ||
         (unspecified(&c.Address) &&
          (connect_port == 0 || s->State == MIME_AFD_STATE_CONNECTED)));
    if (!s->Host || s->Closed)
        status = MimeAfdStatus(WSAENOTSOCK);
    else if (!dgram_disconnect)
        status = check_address(&c.Address, s);
    if (!NT_SUCCESS(status)) {
        unlock();
        return immediate(r, status, 0);
    }
    if (s->State == MIME_AFD_STATE_CONNECTED && s->Type == SOCK_STREAM)
        status = MimeAfdStatus(WSAEISCONN);
    else if (s->State == MIME_AFD_STATE_CONNECTING)
        status = MimeAfdStatus((c.AfdFlags & MIME_AFD_OVERLAPPED) ? WSAEINVAL : WSAEALREADY);
    else if (s->State == MIME_AFD_STATE_LISTENING)
        status = MimeAfdStatus(WSAEINVAL);
    else if (!dgram_disconnect && connect_address_unavailable(&c.Address, s))
        status = connect_failed_now(s, WSAEADDRNOTAVAIL);
    if (!NT_SUCCESS(status)) {
        unlock();
        return immediate(r, status, 0);
    }
    if (dgram_disconnect) {
        if (c.Address.Family == 0)
            c.Address.Family = (USHORT)s->Family;
        memset(c.Address.Data, 0, sizeof(c.Address.Data));
    }
    g_addr = c.Address;
    LONG e = host(MIME_HC_NET_CONNECT, s->Host, pa(&g_addr), 0, 0, 0, nullptr);
    if (e && e != WSAEWOULDBLOCK) {
        status = connect_failed_now(s, e);
        unlock();
        return immediate(r, status, 0);
    }
    s->Bound = TRUE;
    s->ConnectFailed = FALSE;
    s->ConnectReport = FALSE;
    s->SoError = 0;
    s->UdpDisconnected = dgram_disconnect;
    if (dgram_disconnect) {
        s->State = MIME_AFD_STATE_OPEN;
        s->ConnectTime = 0;
        service(s);
        unlock();
        return immediate(r, STATUS_SUCCESS, 0);
    }
    s->Hup = s->PeerClosed = s->Broken = FALSE;
    s->Enabled |= FD_CONNECT | FD_WRITE;
    if (!e) {
        connect_done(s, 0);
        if (!r->Total) {
            service(s);
            unlock();
            return immediate(r, STATUS_SUCCESS, 0);
        }
        r->Kind = AFD_SEND;
        return start_request(s, r, &s->Senders, TRUE);
    }
    s->State = MIME_AFD_STATE_CONNECTING;
    if (!(c.AfdFlags & MIME_AFD_OVERLAPPED) && s->NonBlocking) {
        service(s);
        unlock();
        return immediate(r, STATUS_AFD_WOULD_BLOCK, 0);
    }
    r->Pending = TRUE;
    InsertTailList(&s->Connects, &r->Links);
    service(s);
    unlock();
    return STATUS_PENDING;
}

static NTSTATUS do_accept(PFILE_OBJECT file, AFD_SOCKET *s, HANDLE event, PVOID apc, PVOID context,
                          PIO_STATUS_BLOCK iosb, PVOID input, ULONG in_len)
{
    MIME_AFD_ACCEPT a;
    NTSTATUS status = capture(&a, input, sizeof(a), in_len);
    if (!NT_SUCCESS(status))
        return status;
    PFILE_OBJECT target;
    status = ObReferenceHandle((HANDLE)(ULONG_PTR)a.Socket, IoFileObjectTypeObject, KeGetPreviousMode(),
                               (PVOID *)&target, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    if (target->DeviceObject != g_device || !target->FsContext) {
        ObDereferenceObject(target);
        return MimeAfdStatus(WSAENOTSOCK);
    }
    AFD_REQUEST *r = new_request(file, AFD_ACCEPT, a.Length ? 1 : 0, event, apc, context, iosb, &status);
    if (!r) {
        ObDereferenceObject(target);
        return status;
    }
    r->Accept = target;
    r->AcceptAddresses = (PVOID)(ULONG_PTR)a.Addresses;
    r->AcceptRemoteOnly = !(a.AfdFlags & MIME_AFD_OVERLAPPED) && !a.Length &&
                          (a.AfdFlags & MIME_AFD_ACCEPT_REMOTE_ONLY);
    if (a.Length) {
        r->Buffers[0].Length = a.Length;
        r->Buffers[0].Data = a.Buffer;
        r->Total = a.Length;
    }
    lock();
    AFD_SOCKET *t = target->FsContext;
    if (!s->Host || s->Closed)
        status = MimeAfdStatus(WSAENOTSOCK);
    else if (s->State != MIME_AFD_STATE_LISTENING)
        status = MimeAfdStatus(WSAEINVAL);
    else if (t == s || t->Closed || t->PendingAccept || t->Bound ||
             t->State != MIME_AFD_STATE_OPEN ||
             (t->Host && (t->Type != s->Type || t->Family != s->Family)))
        status = MimeAfdStatus(WSAEINVAL);
    if (!NT_SUCCESS(status)) {
        unlock();
        return immediate(r, status, 0);
    }
    s->Enabled |= FD_ACCEPT;
    BOOLEAN may_pend = (a.AfdFlags & MIME_AFD_OVERLAPPED) || !s->NonBlocking;
    return start_request(s, r, &s->Accepters, may_pend);
}

/* select and WSAPoll: what each socket is ready for, waiting until one is or the timeout ends. */
static ULONG poll_result(AFD_SOCKET *s, ULONG revents)
{
    ULONG r = 0;
    if (revents & MIME_NET_INVALID)
        return MIME_AFD_POLL_INVALID;
    if (s->Type == SOCK_DGRAM) {
        if (revents & MIME_NET_READ)
            r |= MIME_AFD_POLL_READ | MIME_AFD_POLL_DATA;
        if (s->SoError)
            r |= MIME_AFD_POLL_READ | MIME_AFD_POLL_ERROR;
        if (revents & MIME_NET_WRITE)
            r |= MIME_AFD_POLL_WRITE;
        /* measured: a datagram socket whose connect failed stays writable, in the except set, with POLLERR and POLLHUP. */
        if (s->ConnectFailed)
            r |= MIME_AFD_POLL_EXCEPT | MIME_AFD_POLL_ERROR | MIME_AFD_POLL_HUP;
        return r;
    }
    switch (s->State) {
    case MIME_AFD_STATE_LISTENING:
        if (revents & MIME_NET_READ)
            r |= MIME_AFD_POLL_READ | MIME_AFD_POLL_DATA;
        break;
    case MIME_AFD_STATE_CONNECTED:
        if ((revents & MIME_NET_READ) && !s->ShutRead)
            r |= MIME_AFD_POLL_READ | MIME_AFD_POLL_DATA;
        if (revents & MIME_NET_OOB)
            r |= MIME_AFD_POLL_EXCEPT | MIME_AFD_POLL_OOB;
        if (s->Hup || s->Broken)
            r |= MIME_AFD_POLL_READ | MIME_AFD_POLL_HUP;
        else if (s->PeerClosed)
            r |= MIME_AFD_POLL_HUP;
        if (s->Broken)
            r |= MIME_AFD_POLL_ERROR;
        else if ((revents & MIME_NET_WRITE) && !s->ShutWrite)
            r |= MIME_AFD_POLL_WRITE;
        break;
    case MIME_AFD_STATE_OPEN:
        if (s->ConnectFailed)
            r |= MIME_AFD_POLL_EXCEPT | MIME_AFD_POLL_ERROR | MIME_AFD_POLL_HUP;
        break;
    }
    return r;
}

static NTSTATUS do_poll(PVOID input, ULONG in_len, PVOID output, ULONG out_len, ULONG_PTR *information)
{
    MIME_AFD_POLL head;
    NTSTATUS status = capture(&head, input, sizeof(head), in_len);
    if (!NT_SUCCESS(status))
        return status;
    if (head.Count > AFD_MAX_POLL)
        return STATUS_INVALID_PARAMETER;
    ULONG size = sizeof(head) + head.Count * sizeof(MIME_AFD_POLL_ENTRY);
    if (in_len < size || out_len < size)
        return STATUS_INVALID_PARAMETER;
    enum { AFD_POLL_STACK = 16 };
    alignas(16) UCHAR p_stack[sizeof(MIME_AFD_POLL) + AFD_POLL_STACK * sizeof(MIME_AFD_POLL_ENTRY)];
    PFILE_OBJECT files_stack[AFD_POLL_STACK];
    MIME_AFD_POLL *p = (MIME_AFD_POLL *)p_stack;
    PFILE_OBJECT *files = files_stack;
    if (head.Count > AFD_POLL_STACK) {
        p = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED, size, KI_TAG('A', 'f', 'd', 'P'));
        files = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED,
                                head.Count * sizeof(PFILE_OBJECT), KI_TAG('A', 'f', 'd', 'F'));
        if (!p || !files) {
            if (p)
                ExFreePool(p);
            if (files)
                ExFreePool(files);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    status = KiCopyFromUser(p, input, size);
    for (ULONG i = 0; i < head.Count; i++) {
        files[i] = nullptr;
        PFILE_OBJECT f;
        if (NT_SUCCESS(status) && NT_SUCCESS(ObReferenceHandle((HANDLE)(ULONG_PTR)p->Entries[i].Socket,
                                                               IoFileObjectTypeObject, UserMode, (PVOID *)&f, nullptr))) {
            if (f->DeviceObject == g_device && f->FsContext)
                files[i] = f;
            else
                ObDereferenceObject(f);
        }
    }
    AFD_POLLER waiter;
    LONGLONG deadline = head.Timeout > 0 ? (LONGLONG)now() + head.Timeout * 10000 : head.Timeout == 0 ? 0 : -1;
    BOOLEAN registered = FALSE;
    while (NT_SUCCESS(status)) {
        if (registered)
            KeClearEvent(&waiter.Wake);
        lock();
        MimeNetPoll *hp = g_poll_entries;
        ULONG n = 0;
        for (ULONG i = 0; i < head.Count; i++) {
            AFD_SOCKET *s = files[i] ? files[i]->FsContext : nullptr;
            hp[n].socket = s && !s->Closed ? s->Host : 0;
            hp[n].events = 0;
            hp[n].revents = 0;
            hp[n].error = 0;
            n++;
        }
        ULONG64 ignored;
        if (n)
            host(MIME_HC_NET_POLL, pa(hp), n, FALSE, 0, 0, &ignored);
        ULONG ready = 0;
        for (ULONG i = 0; i < head.Count; i++) {
            MIME_AFD_POLL_ENTRY *e = &p->Entries[i];
            AFD_SOCKET *s = files[i] ? files[i]->FsContext : nullptr;
            if (!s || s->Closed) {
                e->Results = MIME_AFD_POLL_INVALID;
            } else if (!s->Host) {
                e->Results = 0;
            } else {
                observe(s, hp[i].revents, hp[i].error);
                signal_select(s, hp[i].revents);
                e->Results = poll_result(s, hp[i].revents);
            }
            if (e->Results & (e->Events | MIME_AFD_POLL_INVALID))
                ready++;
        }
        p->Ready = ready;
        LONGLONG left = deadline < 0 ? -1 : deadline == 0 ? 0 : deadline - (LONGLONG)now();
        if (ready || (deadline >= 0 && left <= 0)) {
            unlock();
            break;
        }
        if (!registered) {
            KeInitializeEvent(&waiter.Wake, NotificationEvent, FALSE);
            InsertTailList(&g_pollers, &waiter.Links);
            registered = TRUE;
        }
        /*
         * watch every socket for what the caller asked, then sleep until the worker ran. a failed connect shows
         * as writable, so errors watch for it only while connecting: a connected socket is writable all along,
         * and its watch would fire at once, every time, for a caller that never asked to write.
         */
        for (ULONG i = 0; i < head.Count; i++) {
            ULONG asked = p->Entries[i].Events;
            AFD_SOCKET *s = files[i] ? files[i]->FsContext : nullptr;
            hp[i].events = 0;
            if (!s || s->Closed)
                continue;
            hp[i].events = (uint16_t)wants(s);
            if ((asked & MIME_AFD_POLL_READ) && (s->Type != SOCK_STREAM || !s->ShutRead))
                hp[i].events |= MIME_NET_READ;
            if (asked & (MIME_AFD_POLL_HUP | MIME_AFD_POLL_ERROR)) {
                if (s->Type == SOCK_STREAM && s->State == MIME_AFD_STATE_CONNECTED) {
                    hp[i].events |= (uint16_t)disconnect_interest(s, hp[i].revents);
                    if ((asked & MIME_AFD_POLL_ERROR) && !s->Broken)
                        hp[i].events |= MIME_NET_ERROR;
                } else {
                    hp[i].events |= MIME_NET_READ;
                }
            }
            if ((asked & (MIME_AFD_POLL_EXCEPT | MIME_AFD_POLL_OOB)) &&
                s->Type == SOCK_STREAM && !s->PeerClosed && !s->Broken &&
                s->State == MIME_AFD_STATE_CONNECTED)
                hp[i].events |= MIME_NET_OOB;
            if ((asked & MIME_AFD_POLL_WRITE) || ((asked & (MIME_AFD_POLL_EXCEPT | MIME_AFD_POLL_ERROR)) &&
                                                  s->State == MIME_AFD_STATE_CONNECTING))
                hp[i].events |= MIME_NET_WRITE;
        }
        if (n)
            host(MIME_HC_NET_POLL, pa(hp), n, MIME_NET_POLL_ARM_ONLY, 0, 0, &ignored);
        unlock();
        LARGE_INTEGER timeout = {.QuadPart = -left};
        NTSTATUS wait = KeWaitForSingleObject(&waiter.Wake, UserRequest, UserMode, TRUE, left < 0 ? nullptr : &timeout);
        if (wait != STATUS_SUCCESS && wait != STATUS_TIMEOUT) {
            /* STATUS_USER_APC is informational: do not loop in kernel mode or turn it into success. */
            status = wait;
            break;
        }
    }
    if (registered) {
        lock();
        RemoveEntryList(&waiter.Links);
        unlock();
    }
    for (ULONG i = 0; i < head.Count; i++) {
        if (files[i])
            ObDereferenceObject(files[i]);
    }
    if (status == STATUS_SUCCESS) {
        NTSTATUS copied = KiCopyToUser(output, p, size);
        if (!NT_SUCCESS(copied))
            status = copied;
        else
            *information = size;
    }
    if (files != files_stack)
        ExFreePool(files);
    if (p != (MIME_AFD_POLL *)p_stack)
        ExFreePool(p);
    return status;
}

static NTSTATUS do_resolve(PVOID input, ULONG in_len, PVOID output, ULONG out_len, ULONG_PTR *information)
{
    MIME_AFD_RESOLVE q;
    NTSTATUS status = capture(&q, input, sizeof(q), in_len);
    if (!NT_SUCCESS(status))
        return status;
    if (!q.Length || q.Length >= sizeof(q.Name))
        return STATUS_INVALID_PARAMETER;
    PUCHAR name = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED, sizeof(q.Name), KI_TAG('A', 'f', 'd', 'N'));
    MIME_AFD_ADDRESS *answers = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED,
                                                AFD_MAX_ANSWERS * sizeof(MIME_AFD_ADDRESS), KI_TAG('A', 'f', 'd', 'A'));
    if (!name || !answers) {
        if (name)
            ExFreePool(name);
        if (answers)
            ExFreePool(answers);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    memcpy(name, q.Name, q.Length);
    AFD_RESOLVER waiter;
    KeInitializeEvent(&waiter.Wake, NotificationEvent, FALSE);
    waiter.Done = FALSE;
    lock();
    ULONG64 id = 0, count = 0;
    LONG e = host(MIME_HC_NET_RESOLVE, pa(name), q.Length, q.Family, 0, 0, &id);
    if (!e && (id & MIME_NET_RESOLVED)) {
        e = host(MIME_HC_NET_ANSWER, id & ~MIME_NET_RESOLVED, pa(answers), AFD_MAX_ANSWERS, 0, 0, &count);
        unlock();
    } else if (!e) {
        waiter.Id = (ULONG)id;
        InsertTailList(&g_resolvers, &waiter.Links);
        unlock();
        NTSTATUS wait = KeWaitForSingleObject(&waiter.Wake, UserRequest, UserMode, FALSE, nullptr);
        lock();
        RemoveEntryList(&waiter.Links);
        if (waiter.Done)
            e = host(MIME_HC_NET_ANSWER, waiter.Id, pa(answers), AFD_MAX_ANSWERS, 0, 0, &count);
        unlock();
        if (!waiter.Done)
            status = wait;
    } else {
        unlock();
    }
    if (NT_SUCCESS(status)) {
        if (e) {
            status = MimeAfdStatus(e);
        } else {
            ULONG bytes = (ULONG)count * sizeof(MIME_AFD_ADDRESS);
            if (bytes > out_len)
                bytes = out_len / sizeof(MIME_AFD_ADDRESS) * sizeof(MIME_AFD_ADDRESS);
            status = KiCopyToUser(output, answers, bytes);
            *information = bytes;
        }
    }
    ExFreePool(answers);
    ExFreePool(name);
    return status;
}

static NTSTATUS do_interfaces(PVOID output, ULONG out_len, ULONG_PTR *information)
{
    MIME_AFD_INTERFACE *list = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED,
                                               AFD_MAX_INTERFACES * sizeof(MIME_AFD_INTERFACE), KI_TAG('A', 'f', 'd', 'I'));
    if (!list)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG64 count = 0;
    lock();
    LONG e = host(MIME_HC_NET_INTERFACES, pa(list), AFD_MAX_INTERFACES, 0, 0, 0, &count);
    unlock();
    NTSTATUS status = MimeAfdStatus(e);
    if (!e) {
        ULONG bytes = (ULONG)count * sizeof(MIME_AFD_INTERFACE);
        if (bytes > out_len)
            bytes = out_len / sizeof(MIME_AFD_INTERFACE) * sizeof(MIME_AFD_INTERFACE);
        status = KiCopyToUser(output, list, bytes);
        *information = bytes;
    }
    ExFreePool(list);
    return status;
}

/* the host's links, addresses, gateways and resolver, for the ip helper. */
static NTSTATUS do_config(PVOID output, ULONG out_len, ULONG_PTR *information)
{
    PUCHAR config = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED, AFD_CONFIG_SIZE, KI_TAG('A', 'f', 'd', 'C'));
    if (!config)
        return STATUS_INSUFFICIENT_RESOURCES;
    /* the host reads its configuration itself, so the sockets need not wait. */
    ULONG64 size = 0;
    LONG e = host(MIME_HC_NET_CONFIG, pa(config), AFD_CONFIG_SIZE, 0, 0, 0, &size);
    NTSTATUS status = MimeAfdStatus(e);
    if (!e) {
        ULONG bytes = size < out_len ? (ULONG)size : out_len;
        if (out_len < sizeof(MIME_AFD_CONFIG)) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            status = KiCopyToUser(output, config, bytes);
            if (NT_SUCCESS(status) && bytes < size)
                status = (NTSTATUS)0x80000005L; /* STATUS_BUFFER_OVERFLOW */
            *information = bytes;
        }
    }
    ExFreePool(config);
    return status;
}

static NTSTATUS do_dhcp6(ULONG in_len, PVOID output, ULONG out_len, ULONG_PTR *information)
{
    if (in_len || !output || out_len < sizeof(MimeDhcp6Snapshot))
        return STATUS_INVALID_PARAMETER;
    MimeDhcp6Snapshot *reply = __atomic_exchange_n(&g_dhcp6_spare, nullptr, __ATOMIC_ACQUIRE);
    BOOLEAN reused = reply != nullptr;
    if (!reply)
        reply = MmAllocateContiguousPages(PAGE_SIZE);
    if (!reply)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (reused)
        memset(reply, 0, PAGE_SIZE);
    ULONG64 size = 0;
    LONG error = host(MIME_HC_NET_DHCP6, pa(reply), sizeof(*reply), 0, 0, 0, &size);
    NTSTATUS status = error == 10045 ? STATUS_NOT_SUPPORTED : error ? MimeAfdStatus(error) : STATUS_INVALID_PARAMETER;
    if (!error && size == sizeof(*reply) && reply->version == MIME_DHCP6_VERSION &&
        reply->count <= MIME_DHCP6_MAX_INTERFACES) {
        status = KiCopyToUser(output, reply, sizeof(*reply));
        if (NT_SUCCESS(status))
            *information = sizeof(*reply);
    }
    MimeDhcp6Snapshot *expected = nullptr;
    if (!__atomic_compare_exchange_n(&g_dhcp6_spare, &expected, reply, FALSE, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        MmFreeContiguousPages(reply, PAGE_SIZE);
    return status;
}

/* every open socket with its addresses, for the tcp and udp tables. */
static NTSTATUS do_sockets(PVOID output, ULONG out_len, ULONG_PTR *information)
{
    ULONG max = out_len / sizeof(MIME_AFD_SOCKET_INFO);
    MIME_AFD_SOCKET_INFO *list = max ? ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED,
                                                       max * sizeof(*list), KI_TAG('A', 'f', 'd', 'L'))
                                     : nullptr;
    if (max && !list)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG count = 0, total = 0;
    lock();
    for (PLIST_ENTRY e = g_sockets.Flink; e != &g_sockets; e = e->Flink) {
        AFD_SOCKET *s = CONTAINING_RECORD(e, AFD_SOCKET, Links);
        if (!s->Host || s->Closed)
            continue;
        total++;
        if (count >= max)
            continue;
        MIME_AFD_SOCKET_INFO *info = &list[count++];
        memset(info, 0, sizeof(*info));
        info->ProcessId = s->ProcessId;
        info->Family = s->Family;
        info->Type = s->Type;
        info->State = s->State;
        info->Bound = s->Bound;
        info->Flags = (s->Hup ? 1 : 0) | (s->ShutWrite ? 2 : 0);
        info->ConnectTime = s->ConnectTime;
        if (!host(MIME_HC_NET_NAME, s->Host, 0, pa(&g_addr), 0, 0, nullptr))
            info->Local = g_addr;
        if (s->State == MIME_AFD_STATE_CONNECTED && !host(MIME_HC_NET_NAME, s->Host, 1, pa(&g_addr), 0, 0, nullptr))
            info->Remote = g_addr;
    }
    unlock();
    NTSTATUS status = count ? KiCopyToUser(output, list, count * sizeof(*list)) : STATUS_SUCCESS;
    if (NT_SUCCESS(status) && count < total)
        status = (NTSTATUS)0x80000005L; /* STATUS_BUFFER_OVERFLOW */
    *information = count * sizeof(*list);
    if (list)
        ExFreePool(list);
    return status;
}

/* requests answered at once, under the lock. */
static NTSTATUS control(AFD_SOCKET *s, ULONG code, PVOID input, ULONG in_len, PVOID output, ULONG out_len,
                        ULONG_PTR *information)
{
    UCHAR in[64];
    NTSTATUS status = STATUS_SUCCESS;
    if (in_len > sizeof(in))
        in_len = sizeof(in);
    if (in_len && !NT_SUCCESS(status = KiCopyFromUser(in, input, in_len)))
        return status;
    LONG e = 0;
    lock();
    if (code == IOCTL_AFD_CREATE) {
        MIME_AFD_CREATE *c = (MIME_AFD_CREATE *)in;
        if (in_len < sizeof(*c)) {
            status = STATUS_INVALID_PARAMETER;
        } else if (s->Host) {
            e = WSAEINVAL;
        } else {
            ULONG64 id;
            e = host(MIME_HC_NET_SOCKET, c->Family, c->Type, c->Protocol, 0, 0, &id);
            if (!e) {
                s->Host = (ULONG)id;
                s->Family = c->Family;
                s->Type = c->Type;
                s->Protocol = c->Protocol;
            }
        }
        goto out;
    }
    if (!s->Host || s->Closed) {
        e = WSAENOTSOCK;
        goto out;
    }
    switch (code) {
    case IOCTL_AFD_BIND: {
        MIME_AFD_ADDRESS *a = (MIME_AFD_ADDRESS *)in;
        if (in_len < sizeof(*a)) {
            e = WSAEFAULT;
        } else if (s->Bound) {
            e = WSAEINVAL;
        } else if (!NT_SUCCESS(status = check_address(a, s))) {
            break;
        } else {
            g_addr = *a;
            e = host(MIME_HC_NET_BIND, s->Host, pa(&g_addr), 0, 0, 0, nullptr);
            if (!e)
                s->Bound = TRUE;
        }
        break;
    }
    case IOCTL_AFD_LISTEN:
        if (in_len < sizeof(ULONG))
            e = WSAEFAULT;
        else if (s->Type != SOCK_STREAM)
            e = 10045; /* WSAEOPNOTSUPP */
        else if (!s->Bound)
            e = WSAEINVAL;
        else if (s->State == MIME_AFD_STATE_CONNECTED || s->State == MIME_AFD_STATE_CONNECTING)
            e = WSAEISCONN;
        else if (!(e = host(MIME_HC_NET_LISTEN, s->Host, *(PULONG)in, 0, 0, 0, nullptr)))
            s->State = MIME_AFD_STATE_LISTENING;
        break;
    case IOCTL_AFD_SHUTDOWN: {
        ULONG how = in_len >= sizeof(ULONG) ? *(PULONG)in : 3;
        if (how > 2) {
            e = WSAEINVAL;
        } else if (s->Type == SOCK_STREAM && s->State != MIME_AFD_STATE_CONNECTED) {
            e = WSAENOTCONN;
        } else {
            e = host(MIME_HC_NET_SHUTDOWN, s->Host, how, 0, 0, 0, nullptr);
            if (e == WSAENOTCONN && s->Type == SOCK_DGRAM)
                e = 0;
            if (!e) {
                if (how != 1)
                    s->ShutRead = TRUE;
                if (how != 0)
                    s->ShutWrite = TRUE;
            }
        }
        break;
    }
    case IOCTL_AFD_NAME: {
        BOOLEAN peer = in_len >= sizeof(ULONG) && *(PULONG)in;
        if (out_len < sizeof(MIME_AFD_ADDRESS)) {
            e = WSAEFAULT;
        } else if (peer && s->Type == SOCK_STREAM && s->State != MIME_AFD_STATE_CONNECTED) {
            e = WSAENOTCONN;
        } else if (!peer && !s->Bound) {
            e = WSAEINVAL;
        } else if (!(e = host(MIME_HC_NET_NAME, s->Host, peer, pa(&g_addr), 0, 0, nullptr))) {
            MIME_AFD_ADDRESS a = g_addr;
            unlock();
            status = KiCopyToUser(output, &a, sizeof(a));
            *information = sizeof(a);
            return status;
        }
        break;
    }
    case IOCTL_AFD_OPTION: {
        MIME_AFD_OPTION *o = (MIME_AFD_OPTION *)in;
        ULONG value = 0;
        if (in_len < sizeof(*o)) {
            e = WSAEFAULT;
            break;
        }
        if (o->Option == MIME_AFD_OPTION_NONBLOCKING) {
            if (o->Set && !o->Value && s->SelectMask)
                e = WSAEINVAL;
            else if (o->Set)
                s->NonBlocking = o->Value != 0;
            value = s->NonBlocking;
        } else if (o->Option == MIME_AFD_OPTION_UDP_CONNRESET) {
            if (s->Type != SOCK_DGRAM)
                e = WSAEINVAL;
            else if (o->Set) {
                s->UdpConnReset = o->Value != 0;
                if (!s->UdpConnReset && s->SoError == WSAECONNRESET)
                    s->SoError = 0;
            }
            value = s->UdpConnReset;
        } else if (o->Option == MIME_NET_OPT_ERROR && !o->Set && s->SoError) {
            value = (ULONG)s->SoError;
            s->SoError = 0;
        } else {
            ULONG64 v = 0;
            e = host(MIME_HC_NET_OPTION, s->Host, o->Option, o->Set, o->Value, 0, &v);
            value = (ULONG)v;
        }
        if (!e && out_len >= sizeof(ULONG)) {
            unlock();
            status = KiCopyToUser(output, &value, sizeof(value));
            *information = sizeof(value);
            return status;
        }
        break;
    }
    case IOCTL_AFD_EVENT_SELECT: {
        MIME_AFD_EVENT_SELECT *sel = (MIME_AFD_EVENT_SELECT *)in;
        if (in_len < sizeof(*sel)) {
            e = WSAEFAULT;
            break;
        }
        PKEVENT event = nullptr;
        if (sel->Mask && sel->Event) {
            status = ObReferenceHandle((HANDLE)(ULONG_PTR)sel->Event, ExEventType, UserMode, (PVOID *)&event, nullptr);
            if (!NT_SUCCESS(status))
                break;
        }
        if (s->SelectEvent)
            ObDereferenceObject(s->SelectEvent);
        s->SelectEvent = event;
        s->SelectMask = event ? sel->Mask : 0;
        s->Enabled = FD_ALL;
        s->Recorded = 0;
        if (event)
            s->NonBlocking = TRUE;
        service(s);
        break;
    }
    case IOCTL_AFD_ENUM_EVENTS: {
        if (out_len < sizeof(MIME_AFD_EVENTS)) {
            e = WSAEFAULT;
            break;
        }
        PKEVENT event = nullptr;
        if (in_len >= sizeof(ULONG64) && *(ULONG64 *)in) {
            HANDLE handle = (HANDLE)(ULONG_PTR)*(ULONG64 *)in;
            if (!NT_SUCCESS(ObReferenceHandle(handle, ExEventType, UserMode, (PVOID *)&event, nullptr))) {
                e = WSAEINVAL;
                break;
            }
        }
        MIME_AFD_EVENTS ev;
        memset(&ev, 0, sizeof(ev));
        ev.Events = s->Recorded;
        for (int i = 0; i < 10; i++)
            ev.Errors[i] = (s->Recorded & (1u << i)) ? s->Errors[i] : 0;
        status = KiCopyToUser(output, &ev, sizeof(ev));
        if (NT_SUCCESS(status)) {
            s->Recorded = 0;
            if (event)
                KeClearEvent(event);
            *information = sizeof(ev);
        }
        if (event)
            ObDereferenceObject(event);
        break;
    }
    case IOCTL_AFD_STATE: {
        if (out_len < sizeof(MIME_AFD_STATE)) {
            e = WSAEFAULT;
            break;
        }
        MIME_AFD_STATE st;
        memset(&st, 0, sizeof(st));
        st.Family = s->Family;
        st.Type = s->Type;
        st.Protocol = s->Protocol;
        st.State = s->State;
        st.Bound = s->Bound;
        st.NonBlocking = s->NonBlocking;
        st.SelectMask = s->SelectMask;
        st.ShutFlags = (s->ShutRead ? 1 : 0) | (s->ShutWrite ? 2 : 0);
        st.ConnectTime = s->ConnectTime;
        unlock();
        status = KiCopyToUser(output, &st, sizeof(st));
        *information = sizeof(st);
        return status;
    }
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }
out:
    unlock();
    if (e)
        return MimeAfdStatus(e);
    return status;
}

/* NtDeviceIoControlFile of a socket file. */
NTSTATUS AfdDeviceControl(PFILE_OBJECT file, HANDLE event, PVOID apc, PVOID context, PIO_STATUS_BLOCK iosb,
                          ULONG code, PVOID input, ULONG in_len, PVOID output, ULONG out_len)
{
    AFD_SOCKET *s = file->FsContext;
    if (!s)
        return STATUS_INVALID_HANDLE;
    switch (code) {
    case IOCTL_AFD_NATIVE_POLL:
        return native_poll(file, event, apc, context, iosb, input, in_len, output, out_len);
    case IOCTL_AFD_NATIVE_RECEIVE:
    case IOCTL_AFD_NATIVE_RECEIVE_DATAGRAM:
        return native_recv(file, s, code == IOCTL_AFD_NATIVE_RECEIVE_DATAGRAM, event, apc, context, iosb, input, in_len);
    case IOCTL_AFD_SEND:
    case IOCTL_AFD_RECV:
        return transfer(file, s, code == IOCTL_AFD_SEND, event, apc, context, iosb, input, in_len);
    case IOCTL_AFD_CONNECT:
        return do_connect(file, s, event, apc, context, iosb, input, in_len);
    case IOCTL_AFD_ACCEPT:
        return do_accept(file, s, event, apc, context, iosb, input, in_len);
    }
    /* the rest answer at once and complete like a synchronous request. */
    PKEVENT ev = nullptr;
    if (event) {
        NTSTATUS s = ObReferenceHandleFor(event, EVENT_MODIFY_STATE, ExEventType, KeGetPreviousMode(), &ev);
        if (!NT_SUCCESS(s))
            return s;
        KeClearEvent(ev);
    }
    ULONG count_kind = IopTakeCountKind();
    NTSTATUS status;
    ULONG_PTR information = 0;
    BOOLEAN pending = FALSE;
    switch (code) {
    case IOCTL_AFD_POLL:
        status = do_poll(input, in_len, output, out_len, &information);
        break;
    case IOCTL_AFD_RESOLVE:
        status = do_resolve(input, in_len, output, out_len, &information);
        break;
    case IOCTL_AFD_INTERFACES:
        status = do_interfaces(output, out_len, &information);
        break;
    case IOCTL_AFD_DHCP6:
        status = do_dhcp6(in_len, output, out_len, &information);
        break;
    case IOCTL_AFD_CONFIG:
        status = do_config(output, out_len, &information);
        break;
    case IOCTL_AFD_SOCKETS:
        status = do_sockets(output, out_len, &information);
        break;
    case IOCTL_AFD_COMPLETE_ASYNC:
    case IOCTL_AFD_COMPLETE: {
        ULONG64 value = 0;
        status = capture(&value, input, sizeof(value), in_len);
        information = (ULONG_PTR)value;
        if (code == IOCTL_AFD_COMPLETE_ASYNC && NT_SUCCESS(status))
            pending = TRUE;
        break;
    }
    default:
        status = control(s, code, input, in_len, output, out_len, &information);
        break;
    }
    complete_sync(file, ev, apc, context, iosb, count_kind, pending, status, information);
    return pending ? STATUS_PENDING : status;
}

/* a receive or a send without flags. */
NTSTATUS AfdReadWrite(PFILE_OBJECT file, BOOLEAN write, HANDLE event, PVOID apc, PVOID context, PIO_STATUS_BLOCK iosb,
                      PVOID buffer, ULONG length)
{
    AFD_SOCKET *s = file->FsContext;
    if (!s)
        return STATUS_INVALID_HANDLE;
    MIME_AFD_BUFFER b = {length, 0, (ULONG64)(ULONG_PTR)buffer};
    MIME_AFD_TRANSFER t;
    memset(&t, 0, sizeof(t));
    t.BufferCount = 1;
    t.AfdFlags = MIME_AFD_OVERLAPPED;
    NTSTATUS status;
    AFD_REQUEST *r = new_request(file, write ? AFD_SEND : AFD_RECV, 1, event, apc, context, iosb, &status);
    if (!r)
        return status;
    r->Buffers[0] = b;
    r->Total = length;
    lock();
    if (!s->Host || s->Closed || (s->Type == SOCK_STREAM && s->State != MIME_AFD_STATE_CONNECTED)) {
        unlock();
        return immediate(r, MimeAfdStatus(s->Host ? WSAENOTCONN : WSAENOTSOCK), 0);
    }
    if (!write)
        s->Enabled |= FD_READ;
    return start_request(s, r, write ? &s->Senders : &s->Receivers, TRUE);
}

static BOOLEAN matches_request(AFD_REQUEST *r, PFILE_OBJECT file, PETHREAD thread, PVOID iosb)
{
    return r->File == file && r->Process == PsCurrentProcess() && (!thread || r->Thread == thread) &&
           (!iosb || ((ULONG_PTR)r->Iosb & ~(ULONG_PTR)1) == (ULONG_PTR)iosb);
}

static void cancel_request(AFD_REQUEST *r)
{
    RemoveEntryList(&r->Links);
    r->Status = STATUS_AFD_CANCELLED;
    r->Information = 0;
    complete_request(r);
}

/* AcceptEx moves to the peer's receive queue while it waits for data.
   The listener still owns the request and its completion. */
static BOOLEAN cancel_accepts(PFILE_OBJECT file, PETHREAD thread, PVOID iosb, BOOLEAN cleanup)
{
    AFD_SOCKET *s = file->FsContext;
    if (cleanup && s->PendingAccept)
        cancel_request(s->PendingAccept);
    if (s->State != MIME_AFD_STATE_LISTENING)
        return FALSE;

    BOOLEAN found = FALSE;
    for (PLIST_ENTRY p = g_sockets.Flink; p != &g_sockets; p = p->Flink) {
        AFD_SOCKET *target = CONTAINING_RECORD(p, AFD_SOCKET, Links);
        AFD_REQUEST *r = target->PendingAccept;
        if (r && (cleanup ? r->File == file : matches_request(r, file, thread, iosb))) {
            cancel_request(r);
            found = TRUE;
        }
    }
    return found;
}

static BOOLEAN cancel_list(LIST_ENTRY *list, PFILE_OBJECT file, PETHREAD thread, PVOID iosb)
{
    BOOLEAN found = FALSE;
    PLIST_ENTRY e = list->Flink;
    while (e != list) {
        AFD_REQUEST *r = CONTAINING_RECORD(e, AFD_REQUEST, Links);
        e = e->Flink;
        if (!matches_request(r, file, thread, iosb))
            continue;
        cancel_request(r);
        found = TRUE;
    }
    return found;
}

/* CancelIo passes the thread, CancelIoEx the status block of one request or neither. */
NTSTATUS AfdCancel(PFILE_OBJECT file, PETHREAD thread, PVOID iosb)
{
    AFD_SOCKET *s = file->FsContext;
    BOOLEAN found = FALSE;
    lock();
    if (s) {
        found |= cancel_native_polls(file, thread, iosb, FALSE);
        found |= cancel_list(&s->Receivers, file, thread, iosb);
        found |= cancel_list(&s->UrgentReceivers, file, thread, iosb);
        found |= cancel_list(&s->Senders, file, thread, iosb);
        found |= cancel_accepts(file, thread, iosb, FALSE);
        if (cancel_list(&s->Connects, file, thread, iosb)) {
            found = TRUE;
            if (IsListEmpty(&s->Connects) && s->State == MIME_AFD_STATE_CONNECTING) {
                /* a cancelled ConnectEx leaves a socket that can only be closed. */
                host(MIME_HC_NET_SHUTDOWN, s->Host, 2, 0, 0, 0, nullptr);
                s->State = MIME_AFD_STATE_OPEN;
                s->ConnectFailed = TRUE;
            }
        }
    }
    unlock();
    return found ? STATUS_SUCCESS : STATUS_NOT_FOUND;
}

BOOLEAN IopIsAfd(PFILE_OBJECT file)
{
    return g_device && file->DeviceObject == g_device;
}

/* ------------------------------------------------------------ the driver */

static NTSTATUS complete_irp(PIRP irp, NTSTATUS status, ULONG_PTR information)
{
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = information;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS NTAPI afd_create(PDEVICE_OBJECT device, PIRP irp)
{
    PFILE_OBJECT file = IoGetCurrentIrpStackLocation(irp)->FileObject;
    AFD_SOCKET *s = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED, sizeof(*s), KI_TAG('A', 'f', 'd', 'S'));
    if (!s)
        return complete_irp(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    memset(s, 0, sizeof(*s));
    InitializeListHead(&s->Receivers);
    InitializeListHead(&s->UrgentReceivers);
    InitializeListHead(&s->Senders);
    InitializeListHead(&s->Connects);
    InitializeListHead(&s->Accepters);
    s->UdpConnReset = TRUE;
    s->Enabled = FD_ALL;
    s->ProcessId = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
    lock();
    InsertTailList(&g_sockets, &s->Links);
    unlock();
    file->FsContext = s;
    return complete_irp(irp, STATUS_SUCCESS, 0);
}

/* the last handle is gone: pending requests end and the host socket closes. */
static NTSTATUS NTAPI afd_cleanup(PDEVICE_OBJECT device, PIRP irp)
{
    PFILE_OBJECT file = IoGetCurrentIrpStackLocation(irp)->FileObject;
    AFD_SOCKET *s = file->FsContext;
    if (s) {
        lock();
        s->Closed = TRUE;
        cancel_native_polls(file, nullptr, nullptr, TRUE);
        service_native_polls();
        fail_list(&s->Receivers, STATUS_AFD_CANCELLED);
        fail_list(&s->UrgentReceivers, STATUS_AFD_CANCELLED);
        fail_list(&s->Senders, STATUS_AFD_CANCELLED);
        fail_list(&s->Connects, STATUS_AFD_CANCELLED);
        cancel_accepts(file, nullptr, nullptr, TRUE);
        if (s->Host)
            host(MIME_HC_NET_CLOSE, s->Host, 0, 0, 0, 0, nullptr);
        s->Host = 0;
        if (s->SelectEvent)
            ObDereferenceObject(s->SelectEvent);
        s->SelectEvent = nullptr;
        RemoveEntryList(&s->Links);
        InitializeListHead(&s->Links);
        wake_pollers();
        unlock();
    }
    return complete_irp(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI afd_close(PDEVICE_OBJECT device, PIRP irp)
{
    PFILE_OBJECT file = IoGetCurrentIrpStackLocation(irp)->FileObject;
    if (file->FsContext) {
        ExFreePool(file->FsContext);
        file->FsContext = nullptr;
    }
    return complete_irp(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI afd_volume(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    if (stack->Parameters.QueryVolume.FsInformationClass != FileFsDeviceInformation)
        return complete_irp(irp, STATUS_INVALID_PARAMETER, 0);
    if (stack->Parameters.QueryVolume.Length < sizeof(FILE_FS_DEVICE_INFORMATION))
        return complete_irp(irp, STATUS_BUFFER_TOO_SMALL, 0);
    /* like windows, GetFileType calls a socket a pipe. */
    FILE_FS_DEVICE_INFORMATION *info = irp->AssociatedIrp.SystemBuffer;
    info->DeviceType = FILE_DEVICE_NAMED_PIPE;
    info->Characteristics = 0;
    return complete_irp(irp, STATUS_SUCCESS, sizeof(*info));
}

static NTSTATUS NTAPI AfdDriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    driver->MajorFunction[IRP_MJ_CREATE] = afd_create;
    driver->MajorFunction[IRP_MJ_CLEANUP] = afd_cleanup;
    driver->MajorFunction[IRP_MJ_CLOSE] = afd_close;
    driver->MajorFunction[IRP_MJ_QUERY_VOLUME_INFORMATION] = afd_volume;
    UNICODE_STRING name = RTL_CONSTANT_STRING(MIME_AFD_DEVICE);
    return IoCreateDevice(driver, 0, &name, FILE_DEVICE_NETWORK, 0, FALSE, &g_device);
}

static NTSTATUS NTAPI TcpipDriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    return STATUS_SUCCESS;
}

void IopInitializeAfd(void)
{
    KeInitializeMutex(&g_lock, 0);
    KeInitializeEvent(&g_work, SynchronizationEvent, FALSE);
    InitializeListHead(&g_sockets);
    InitializeListHead(&g_pollers);
    InitializeListHead(&g_native_polls);
    InitializeListHead(&g_resolvers);
    g_bounce = ExAllocatePool2(POOL_FLAG_NON_PAGED, AFD_CHUNK, KI_TAG('A', 'f', 'd', 'B'));
    if (!g_bounce) {
        KiLogPrintf("afd has no bounce buffer");
        return;
    }
    NTSTATUS status = IoCreateDriver(L"\\Driver\\AFD", AfdDriverEntry, nullptr);
    if (!NT_SUCCESS(status)) {
        KiLogPrintf("afd failed to start: %08x", status);
        return;
    }
    status = PsCreateSystemThread(nullptr, 0, nullptr, nullptr, nullptr, worker, nullptr);
    if (!NT_SUCCESS(status))
        KiLogPrintf("afd has no worker: %08x", status);
    /* the transport is the host's, its driver object tells services that depend on Tcpip that it runs. */
    status = IoCreateDriver(L"\\Driver\\Tcpip", TcpipDriverEntry, nullptr);
    if (!NT_SUCCESS(status))
        KiLogPrintf("tcpip driver object failed: %08x", status);
}
