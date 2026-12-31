/* background process owning the VM, Cocoa run loop and control socket. */
#include "audio/audio.h"
#include "camera/camera.h"
#include "instance.h"
#include "vmm/boot_record.h"
#include "ipc.h"
#include "mime_cli.h"
#include "ui/ui.h"
#include "vmm/vmm.h"
#include "gpu/gpu.h"

#include <errno.h>
#include <fcntl.h>
#include <execinfo.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>
#ifdef __APPLE__
#include <spawn.h>
extern char **environ;
#endif
#ifdef __linux__
#include <sys/prctl.h>
#include <ucontext.h>
#endif

#define MAX_RUNS 256

/* Only congested streams need a queue. A client which has completely
 * stopped reading must not consume unlimited memory or stall guest events. */
#define RUN_OUTPUT_LIMIT (8u << 20)
#define TOTAL_OUTPUT_LIMIT (64u << 20)
typedef struct PendingReply {
    struct PendingReply *next;
    size_t length, offset;
    bool terminal_error;
    uint8_t bytes[];
} PendingReply;

/*
 * a Mime run connection: its client thread owns the descriptor and reads input and signals; guest events write
 * replies until completion.
 */
typedef struct PendingRun {
    bool used;
    bool finished; /* terminal reply or disconnect. */
    uint64_t request_id;
    int fd;
    unsigned next_write, serving; /* outstanding tickets keep the slot and fd alive. */
    PendingReply *head, *tail; /* nonempty while the drain thread owns the socket writer */
    size_t buffered;
    uint32_t in_flight; /* console input sent and not read by the guest yet. */
} PendingRun;

static MimeVm g_vm;
static const MimePaths *g_paths;

const MimePaths *mime_daemon_paths(void)
{
    return g_paths;
}

static int g_listen_fd = -1;
static uint64_t g_start_ns;
static uint64_t g_next_request = 1;
static pthread_mutex_t g_runs_lock = PTHREAD_MUTEX_INITIALIZER;
static PendingRun g_runs[MAX_RUNS];
static pthread_cond_t g_credit = PTHREAD_COND_INITIALIZER; /* in_flight went down. */
static pthread_cond_t g_writers = PTHREAD_COND_INITIALIZER;
static size_t g_buffered;
static int g_stop_fds[16];
static int g_stop_count;

static void cleanup_files(void)
{
    if (g_paths) {
        unlink(g_paths->socket);
        unlink(g_paths->pidfile);
    }
}

static PendingRun *find_run(uint64_t request_id)
{
    for (int i = 0; i < MAX_RUNS; i++)
        if (g_runs[i].used && g_runs[i].request_id == request_id)
            return &g_runs[i];
    return nullptr;
}

static ssize_t try_send_reply(int fd, uint32_t type, const void *payload, uint32_t size)
{
    if (size > MIME_IPC_MAX_PAYLOAD)
        return -1;
    MimeIpcHeader h = {type, size};
    struct iovec iov[] = {{&h, sizeof(h)}, {(void *)payload, size}};
    struct msghdr msg = {.msg_iov = iov, .msg_iovlen = size ? 2 : 1};
    ssize_t n;
    do {
        n = sendmsg(fd, &msg, MSG_DONTWAIT);
    } while (n < 0 && errno == EINTR);
    return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : n;
}

static void pop_reply(PendingRun *r)
{
    PendingReply *p = r->head;
    r->head = p->next;
    if (!r->head)
        r->tail = nullptr;
    r->buffered -= sizeof(*p) + p->length;
    g_buffered -= sizeof(*p) + p->length;
    free(p);
}

/* No guest event thread waits for a reader. The head remains linked while
 * sending so the slot and fd cannot be reused, even after a disconnect. */
static void *drain_run(void *arg)
{
    PendingRun *r = arg;
    pthread_mutex_lock(&g_runs_lock);
    while (r->head) {
        PendingReply *p = r->head;
        int fd = r->fd;
        pthread_mutex_unlock(&g_runs_lock);
        while (p->offset < p->length) {
            ssize_t n = send(fd, p->bytes + p->offset, p->length - p->offset, MSG_DONTWAIT);
            if (n > 0) {
                p->offset += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                struct pollfd writable = {.fd = fd, .events = POLLOUT};
                int ready = poll(&writable, 1, 10000);
                if ((ready > 0 && (writable.revents & POLLOUT)) || (ready < 0 && errno == EINTR))
                    continue;
            }
            break;
        }
        bool failed = p->offset != p->length;
        if (failed || p->terminal_error)
            shutdown(fd, SHUT_RDWR);
        pthread_mutex_lock(&g_runs_lock);
        pop_reply(r);
        if (failed) {
            r->finished = true;
            while (r->head)
                pop_reply(r);
            pthread_cond_broadcast(&g_credit);
        }
    }
    pthread_cond_broadcast(&g_writers);
    pthread_mutex_unlock(&g_runs_lock);
    return nullptr;
}

static bool queue_reply(PendingRun *r, uint32_t type, const void *payload, uint32_t size, size_t offset)
{
    MimeIpcHeader h = {type, size};
    size_t bytes = sizeof(PendingReply) + sizeof(h) + size;
    if (size > MIME_IPC_MAX_PAYLOAD || bytes > RUN_OUTPUT_LIMIT - r->buffered ||
        bytes > TOTAL_OUTPUT_LIMIT - g_buffered)
        return false;
    PendingReply *p = malloc(bytes);
    if (!p)
        return false;
    *p = (PendingReply){.length = sizeof(h) + size, .offset = offset, .terminal_error = type == MIME_IPC_ERROR};
    memcpy(p->bytes, &h, sizeof(h));
    if (size)
        memcpy(p->bytes + sizeof(h), payload, size);
    if (r->tail) {
        r->tail->next = p;
    } else {
        pthread_t worker;
        if (pthread_create(&worker, nullptr, drain_run, r) != 0) {
            free(p);
            return false;
        }
        pthread_detach(worker);
        r->head = p;
    }
    r->tail = p;
    r->buffered += bytes;
    g_buffered += bytes;
    return true;
}

/* Called with g_runs_lock held. Only writers for this run wait for their turn. */
static void send_run_locked(PendingRun *r, uint32_t type, const void *payload, uint32_t size)
{
    unsigned ticket = r->next_write++;
    while (r->serving != ticket)
        pthread_cond_wait(&g_writers, &g_runs_lock);
    if (!r->finished) {
        int fd = r->fd;
        ssize_t n = 0;
        if (!r->head) {
            pthread_mutex_unlock(&g_runs_lock);
            n = try_send_reply(fd, type, payload, size);
            pthread_mutex_lock(&g_runs_lock);
        }
        bool complete = n >= 0 && (size_t)n == sizeof(MimeIpcHeader) + size;
        bool sent = complete || (n >= 0 && !r->finished && queue_reply(r, type, payload, size, (size_t)n));
        if (!sent || (complete && type == MIME_IPC_ERROR))
            shutdown(fd, SHUT_RDWR);
        if (!sent || type == MIME_IPC_EXIT || type == MIME_IPC_ERROR) {
            r->finished = true;
            pthread_cond_broadcast(&g_credit);
        }
    }
    r->serving++;
    if (r->serving != r->next_write || r->finished)
        pthread_cond_broadcast(&g_writers);
}

static void notify_run(uint64_t request_id, uint32_t type, const void *payload, uint32_t size)
{
    pthread_mutex_lock(&g_runs_lock);
    PendingRun *r = find_run(request_id);
    if (r && !r->finished)
        send_run_locked(r, type, payload, size);
    pthread_mutex_unlock(&g_runs_lock);
}

static const char *status_text(uint32_t status)
{
    switch (status) {
    case 0xC0000034: return "file not found";
    case 0xC000003A: return "path not found";
    case 0xC000007B: return "invalid or unsupported windows executable";
    case 0xC0000135: return "a required dll was not found";
    case 0xC0000139: return "an imported function was not found";
    case 0xC0000017: return "out of memory";
    case 0xC0000022: return "access denied";
    default: return "process creation failed";
    }
}

#define RESTARTED_ENV "MIME_RESTARTED_BY"

/* the machine that asked for a restart left the name of the asker to the one that replaces it. */
static void notify_restarted(void)
{
    const char *by = getenv(RESTARTED_ENV);
    if (!by)
        return;
    MimeShellToast *toast = calloc(1, sizeof(*toast));
    if (toast) {
        char body[128];
        if (by[0])
            snprintf(body, sizeof(body), "%s asked for a restart. Programs can run again.", by);
        else
            snprintf(body, sizeof(body), "A program asked for a restart. Programs can run again.");
        toast->op = MIME_SHELL_TOAST_SHOW;
        /* no guest toast has this id, so the guest drops what the desktop answers. */
        toast->id = 0xFFFFFF00u;
        mime_utf8_to_utf16(toast->app, 64, "Mime");
        mime_utf8_to_utf16(toast->tag, 64, "restarted");
        mime_utf8_to_utf16(toast->title, 256, "Mime has restarted");
        mime_utf8_to_utf16(toast->body, 1024, body);
        uint64_t value = 0;
        if (mime_ui_shell(toast, sizeof(*toast), &value) != MIME_HC_STATUS_OK) {
#ifdef __APPLE__
            /* the ui has no notifications of its own there, the system's script runner posts one. */
            char script[256];
            /* the name comes from the guest and goes inside a quoted string. */
            for (char *c = body; *c; c++)
                if (*c == '"' || *c == '\\')
                    *c = '\'';
            snprintf(script, sizeof(script), "display notification \"%s\" with title \"Mime has restarted\"", body);
            char *argv[] = {"osascript", "-e", script, nullptr};
            pid_t pid;
            if (posix_spawn(&pid, "/usr/bin/osascript", nullptr, nullptr, argv, environ) != 0)
#endif
                mime_info("the desktop shows no notification of the restart");
        }
        free(toast);
    }
    mime_info("the machine has restarted%s%s", by[0] ? " for " : "", by);
    unsetenv(RESTARTED_ENV);
}

void mime_daemon_guest_event(MimeVm *vm, const MimeCtrlHeader *msg)
{
    switch (msg->type) {
    case MIME_EVT_READY:
        mime_info("guest kernel is ready");
        vm->guest_ready = true;
        notify_restarted();
        break;
    case MIME_EVT_PROCESS_STARTED: {
        const MimeEvtProcess *p = (const MimeEvtProcess *)msg;
        mime_info("request %llu started as process %u", (unsigned long long)p->request_id, p->process_id);
        uint32_t subsystem = p->status;
        notify_run(p->request_id, MIME_IPC_STARTED, &subsystem, sizeof(subsystem));
        break;
    }
    case MIME_EVT_CONSOLE_OUTPUT:
    case MIME_EVT_CONSOLE_MODE:
    case MIME_EVT_CONSOLE_READ: {
        const MimeCtrlConsole *c = (const MimeCtrlConsole *)msg;
        if (msg->size < sizeof(*c) || sizeof(*c) + c->length > msg->size)
            break;
        if (msg->type == MIME_EVT_CONSOLE_OUTPUT) {
            notify_run(c->request_id, c->value == 2 ? MIME_IPC_STDERR : MIME_IPC_OUTPUT, c + 1, c->length);
        } else if (msg->type == MIME_EVT_CONSOLE_MODE) {
            notify_run(c->request_id, MIME_IPC_CONSOLE_MODE, &c->value, sizeof(c->value));
        } else {
            pthread_mutex_lock(&g_runs_lock);
            PendingRun *r = find_run(c->request_id);
            if (r)
                r->in_flight -= MIME_MIN(r->in_flight, c->value);
            pthread_cond_broadcast(&g_credit);
            pthread_mutex_unlock(&g_runs_lock);
        }
        break;
    }
    case MIME_EVT_PROCESS_EXIT: {
        const MimeEvtProcess *p = (const MimeEvtProcess *)msg;
        mime_info("process %u exited with code %u", p->process_id, p->status);
        mime_ui_process_exit(p->process_id);
        int32_t code = (int32_t)p->status;
        notify_run(p->request_id, MIME_IPC_EXIT, &code, sizeof(code));
        break;
    }
    case MIME_EVT_RUN_FAILED: {
        const MimeEvtProcess *p = (const MimeEvtProcess *)msg;
        char text[160];
        snprintf(text, sizeof(text), "%s (status 0x%08X)", status_text(p->status), p->status);
        mime_warn("request %llu failed: %s", (unsigned long long)p->request_id, text);
        notify_run(p->request_id, MIME_IPC_ERROR, text, (uint32_t)strlen(text) + 1);
        break;
    }
    case MIME_EVT_DEBUG_OUTPUT: {
        const MimeEvtDebugOutput *d = (const MimeEvtDebugOutput *)msg;
        if (sizeof(*d) + d->length > msg->size)
            break;
        const char *text = (const char *)(d + 1);
        mime_info("debug output [pid %u]: %.*s", d->process_id, (int)d->length, text);
        if (d->request_id)
            notify_run(d->request_id, MIME_IPC_DEBUG, text, d->length);
        break;
    }
    default:
        mime_warn("unknown guest event %u", msg->type);
        break;
    }
}

static void complete_stop_requests(uint32_t reply)
{
    int fds[MIME_ARRAY_COUNT(g_stop_fds)];
    pthread_mutex_lock(&g_runs_lock);
    int count = g_stop_count;
    memcpy(fds, g_stop_fds, (size_t)count * sizeof(*fds));
    g_stop_count = 0;
    pthread_mutex_unlock(&g_runs_lock);
    for (int i = 0; i < count; i++) {
        try_send_reply(fds[i], reply, nullptr, 0);
        close(fds[i]);
    }
}

void mime_daemon_shutdown_failed(void)
{
    complete_stop_requests(MIME_IPC_STOP_FAILED);
}

void mime_daemon_guest_halted(MimeVm *vm, int exit_code)
{
    pthread_mutex_lock(&g_runs_lock);
    for (int i = 0; i < MAX_RUNS; i++) {
        if (g_runs[i].used && !g_runs[i].finished) {
            static const char text[] = "the machine stopped";
            send_run_locked(&g_runs[i], MIME_IPC_ERROR, text, sizeof(text));
        }
    }
    pthread_mutex_unlock(&g_runs_lock);
    complete_stop_requests(exit_code ? MIME_IPC_STOP_FAILED : MIME_IPC_OK);
    vm->halted = true;
    cleanup_files();
    mime_ui_stop();
}

static bool is_windows_path(const char *p)
{
    return ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':';
}

static void append_arg(char *cmdline, size_t size, const char *arg)
{
    size_t n = strlen(cmdline);
    bool quote = !*arg || strpbrk(arg, " \t\"") != nullptr;
    if (n && n + 1 < size)
        cmdline[n++] = ' ';
    if (quote && n + 1 < size)
        cmdline[n++] = '"';
    for (const char *p = arg; *p && n + 2 < size; p++) {
        if (*p == '"')
            cmdline[n++] = '\\';
        cmdline[n++] = *p;
    }
    if (quote && n + 1 < size)
        cmdline[n++] = '"';
    cmdline[n] = 0;
}

/* starts a run; returns its request id, or 0 after answering with an error and closing. */
static uint64_t handle_run(int fd, char *payload, uint32_t size)
{
    char *args[256];
    int argc = 0;
    if (size < sizeof(MimeIpcRun) + 1) {
        close(fd);
        return 0;
    }
    MimeIpcRun header;
    memcpy(&header, payload, sizeof(header));
    payload += sizeof(header);
    size -= sizeof(header);
    char *cwd = payload;
    char *p = payload + strlen(payload) + 1;
    while (p < payload + size && argc < 256) {
        args[argc++] = p;
        p += strlen(p) + 1;
    }
    if (argc < 1) {
        const char *text = "no program given";
        mime_ipc_send(fd, MIME_IPC_ERROR, text, (uint32_t)strlen(text) + 1);
        close(fd);
        return 0;
    }

    char image[MIME_PATH_MAX], guest_cwd[MIME_PATH_MAX];
    if (is_windows_path(args[0])) {
        mime_strlcpy(image, args[0], sizeof(image));
        mime_strlcpy(guest_cwd, "C:\\Windows\\System32", sizeof(guest_cwd));
        mime_paths_to_guest(g_paths, cwd, guest_cwd, sizeof(guest_cwd));
    } else {
        char joined[MIME_PATH_MAX], resolved[PATH_MAX];
        if (args[0][0] == '/')
            mime_strlcpy(joined, args[0], sizeof(joined));
        else
            mime_path_join(joined, sizeof(joined), cwd, args[0]);
        if (!realpath(joined, resolved)) {
            char text[MIME_PATH_MAX + 64];
            snprintf(text, sizeof(text), "%s: %s", args[0], strerror(errno));
            mime_ipc_send(fd, MIME_IPC_ERROR, text, (uint32_t)strlen(text) + 1);
            close(fd);
            return 0;
        }
        mime_paths_to_guest(g_paths, resolved, image, sizeof(image));
        mime_paths_to_guest(g_paths, cwd, guest_cwd, sizeof(guest_cwd));
    }

    char cmdline[8192] = {};
    append_arg(cmdline, sizeof(cmdline), image);
    for (int i = 1; i < argc; i++)
        append_arg(cmdline, sizeof(cmdline), args[i]);

    uint16_t w_image[MIME_PATH_MAX], w_cmdline[8192], w_cwd[MIME_PATH_MAX];
    uint32_t n_image = (uint32_t)mime_utf8_to_utf16(w_image, MIME_ARRAY_COUNT(w_image), image);
    uint32_t n_cmd = (uint32_t)mime_utf8_to_utf16(w_cmdline, MIME_ARRAY_COUNT(w_cmdline), cmdline);
    uint32_t n_cwd = (uint32_t)mime_utf8_to_utf16(w_cwd, MIME_ARRAY_COUNT(w_cwd), guest_cwd);
    uint32_t msg_size = (uint32_t)(sizeof(MimeCtrlRun) + (n_image + n_cmd + n_cwd) * 2);
    if (msg_size > MIME_CTRL_MAX_MESSAGE) {
        const char *text = "command line too long";
        mime_ipc_send(fd, MIME_IPC_ERROR, text, (uint32_t)strlen(text) + 1);
        close(fd);
        return 0;
    }
    uint8_t *buf = mime_xcalloc(1, msg_size);
    MimeCtrlRun *run = (MimeCtrlRun *)buf;
    run->header.type = MIME_CTRL_RUN;
    run->header.size = msg_size;
    run->image_chars = n_image;
    run->cmdline_chars = n_cmd;
    run->cwd_chars = n_cwd;
    run->flags = header.flags & (MIME_RUN_TTY_INPUT | MIME_RUN_TTY_OUTPUT | MIME_RUN_TTY_ERROR);
    /* grants requested administrator rights when machine policy permits. */
    char file[MIME_PATH_MAX];
    if (mime_paths_to_host(g_paths, image, file, sizeof(file)))
        run->flags |= mime_pe_run_level(file) << MIME_RUN_LEVEL_SHIFT;
    run->console_size = header.console_size;
    run->console_cursor = header.console_cursor;
    uint16_t *strings = (uint16_t *)(run + 1);
    memcpy(strings, w_image, n_image * 2);
    memcpy(strings + n_image, w_cmdline, n_cmd * 2);
    memcpy(strings + n_image + n_cmd, w_cwd, n_cwd * 2);

    pthread_mutex_lock(&g_runs_lock);
    int slot = -1;
    for (int i = 0; i < MAX_RUNS; i++) {
        if (!g_runs[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        pthread_mutex_unlock(&g_runs_lock);
        free(buf);
        const char *text = "too many running programs";
        mime_ipc_send(fd, MIME_IPC_ERROR, text, (uint32_t)strlen(text) + 1);
        close(fd);
        return 0;
    }
    run->request_id = g_next_request++;
    g_runs[slot] = (PendingRun){.used = true, .request_id = run->request_id, .fd = fd};
    pthread_mutex_unlock(&g_runs_lock);

    mime_info("run request %llu: %s (cwd %s)", (unsigned long long)run->request_id, cmdline, guest_cwd);
    uint64_t id = run->request_id;
    mime_vm_queue_ctrl(&g_vm, buf, msg_size);
    free(buf);
    return id;
}

static void queue_console(uint32_t type, uint64_t request, uint32_t value, const void *data, uint32_t length)
{
    uint8_t buf[sizeof(MimeCtrlConsole) + 4096];
    MimeCtrlConsole *c = (MimeCtrlConsole *)buf;
    c->header.type = type;
    c->header.size = (uint32_t)(sizeof(*c) + length);
    c->request_id = request;
    c->value = value;
    c->length = length;
    if (length)
        memcpy(c + 1, data, length);
    mime_vm_queue_ctrl(&g_vm, buf, c->header.size);
}

/*
 * relays input, control events and size changes until disconnect. closing the console sends guest programs
 * CTRL_CLOSE_EVENT.
 */
static void serve_run(int fd, uint64_t request)
{
    MimeIpcHeader h;
    void *payload;
    while (mime_ipc_recv(fd, &h, &payload)) {
        const uint8_t *data = payload;
        if (h.type == MIME_IPC_INPUT) {
            uint32_t off = 0;
            do {
                uint32_t n = MIME_MIN(h.size - off, 4096u);
                pthread_mutex_lock(&g_runs_lock);
                PendingRun *r = find_run(request);
                while (r && !r->finished && r->in_flight + n > MIME_CONSOLE_INPUT_WINDOW)
                    pthread_cond_wait(&g_credit, &g_runs_lock);
                bool live = r && !r->finished;
                if (live)
                    r->in_flight += n;
                pthread_mutex_unlock(&g_runs_lock);
                if (!live)
                    break;
                queue_console(MIME_CTRL_CONSOLE_INPUT, request, 0, data + off, n);
                off += n;
            } while (off < h.size);
        } else if ((h.type == MIME_IPC_SIGNAL || h.type == MIME_IPC_RESIZE) && h.size >= sizeof(uint32_t)) {
            uint32_t value;
            memcpy(&value, data, sizeof(value));
            queue_console(h.type == MIME_IPC_SIGNAL ? MIME_CTRL_CONSOLE_EVENT : MIME_CTRL_CONSOLE_SIZE, request, value,
                          nullptr, 0);
        }
        free(payload);
    }
    queue_console(MIME_CTRL_CONSOLE_EVENT, request, 2 /* CTRL_CLOSE_EVENT */, nullptr, 0);
    pthread_mutex_lock(&g_runs_lock);
    PendingRun *r = find_run(request);
    if (r) {
        r->finished = true;
        shutdown(fd, SHUT_RDWR);
        while (r->serving != r->next_write || r->head)
            pthread_cond_wait(&g_writers, &g_runs_lock);
        r->used = false;
    }
    pthread_cond_broadcast(&g_credit);
    pthread_mutex_unlock(&g_runs_lock);
    close(fd);
}

/* ------------------------------------------------------------------ settings of this machine session. */

typedef struct Setting {
    const char *name;
    const char *values; /* what it takes, for the error of a wrong value. */
    const char *(*get)(void);
    bool (*set)(const char *value);
} Setting;

static const char *get_internet(void)
{
    return mime_net_offline() ? "off" : "on";
}

static bool set_internet(const char *value)
{
    if (strcmp(value, "on") && strcmp(value, "off"))
        return false;
    mime_net_set_offline(!strcmp(value, "off"));
    return true;
}

static const Setting g_settings[] = {
    {"internet", "on or off", get_internet, set_internet},
};

static void send_error(int fd, const char *text)
{
    mime_ipc_send(fd, MIME_IPC_ERROR, text, (uint32_t)strlen(text) + 1);
}

static void handle_config(int fd, const char *payload, uint32_t size)
{
    const char *name = size ? payload : nullptr;
    const char *value = name && strlen(name) + 1 < size ? name + strlen(name) + 1 : nullptr;
    char reply[1024], text[256];
    size_t length = 0;
    for (size_t i = 0; i < MIME_ARRAY_COUNT(g_settings); i++) {
        const Setting *s = &g_settings[i];
        if (name && strcmp(name, s->name))
            continue;
        if (value && !s->set(value)) {
            snprintf(text, sizeof(text), "%s takes %s", s->name, s->values);
            send_error(fd, text);
            return;
        }
        const char *current = s->get();
        if (length + strlen(s->name) + strlen(current) + 2 > sizeof(reply))
            break;
        memcpy(reply + length, s->name, strlen(s->name) + 1);
        length += strlen(s->name) + 1;
        memcpy(reply + length, current, strlen(current) + 1);
        length += strlen(current) + 1;
    }
    if (name && !length) {
        snprintf(text, sizeof(text), "unknown setting '%s'", name);
        send_error(fd, text);
        return;
    }
    mime_ipc_send(fd, MIME_IPC_CONFIG_REPLY, reply, (uint32_t)length);
}

static uint32_t collect_stop_snapshots(void)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint32_t reply;
    pthread_mutex_lock(&lock);
    if (!reply) {
        for (uint32_t i = 0; i < g_vm.vcpu_count; i++) {
            __atomic_store_n(&g_vm.vcpus[i].stop_snapshot, MIME_SNAPSHOT_REQUESTED, __ATOMIC_RELEASE);
            mime_vcpu_kick(&g_vm.vcpus[i]);
        }
        uint64_t deadline = mime_now_ns() + 500000000ull;
        uint32_t complete;
        for (;;) {
            uint32_t pending = 0;
            complete = 0;
            for (uint32_t i = 0; i < g_vm.vcpu_count; i++) {
                enum MimeStopSnapshot state = __atomic_load_n(&g_vm.vcpus[i].stop_snapshot, __ATOMIC_ACQUIRE);
                complete += state == MIME_SNAPSHOT_COMPLETE;
                pending += state == MIME_SNAPSHOT_REQUESTED;
            }
            if (!pending || mime_now_ns() >= deadline)
                break;
            usleep(1000);
        }
        if (complete < g_vm.vcpu_count)
            mime_warn("forced shutdown: captured %u of %u vCPU snapshots", complete, g_vm.vcpu_count);
        reply = complete == g_vm.vcpu_count ? MIME_IPC_STOP_SNAPSHOT_COMPLETE : MIME_IPC_STOP_SNAPSHOT_INCOMPLETE;
    }
    pthread_mutex_unlock(&lock);
    return reply;
}

static void *client_thread(void *arg)
{
    int fd = (int)(intptr_t)arg;
    MimeIpcHeader h;
    void *payload;
    if (!mime_ipc_recv(fd, &h, &payload)) {
        close(fd);
        return nullptr;
    }
    switch (h.type) {
    case MIME_IPC_STATUS: {
        MimeIpcStatus st = {};
        st.ready = g_vm.guest_ready;
        st.pid = (uint32_t)getpid();
        st.uptime_ms = (mime_now_ns() - g_start_ns) / 1000000;
        pthread_mutex_lock(&g_runs_lock);
        for (int i = 0; i < MAX_RUNS; i++)
            st.running_programs += g_runs[i].used;
        pthread_mutex_unlock(&g_runs_lock);
        if (g_vm.shared)
            st.user_processes = __atomic_load_n(&g_vm.shared->user_processes, __ATOMIC_ACQUIRE);
        st.build_id_size = (uint32_t)mime_build_id(st.build_id);
        mime_ipc_send(fd, MIME_IPC_STATUS_REPLY, &st, sizeof(st));
        close(fd);
        break;
    }
    case MIME_IPC_RUN:
        if (!g_vm.guest_ready) {
            const char *text = "the machine is still booting";
            mime_ipc_send(fd, MIME_IPC_ERROR, text, (uint32_t)strlen(text) + 1);
            close(fd);
        } else {
            uint64_t request = handle_run(fd, payload, h.size);
            free(payload);
            payload = nullptr;
            if (request)
                serve_run(fd, request);
        }
        break;
    case MIME_IPC_STOP: {
        mime_info("shutdown requested");
        if (payload && h.size >= sizeof(MimeIpcStop) && (((const MimeIpcStop *)payload)->flags & MIME_SHUTDOWN_FORCE)) {
            uint32_t snapshot = collect_stop_snapshots();
            if (!mime_ipc_send(fd, snapshot, nullptr, 0))
                mime_warn("forced shutdown: could not acknowledge snapshot collection");
            mime_boot_note(MIME_BOOT_FORCE_SNAPSHOT, snapshot == MIME_IPC_STOP_SNAPSHOT_COMPLETE ? 1 : 2);
        }
        pthread_mutex_lock(&g_runs_lock);
        bool registered = g_stop_count < (int)MIME_ARRAY_COUNT(g_stop_fds);
        if (registered)
            g_stop_fds[g_stop_count++] = fd;
        pthread_mutex_unlock(&g_runs_lock);
        if (!registered)
            close(fd);
        if (g_vm.guest_ready) {
            MimeCtrlShutdown msg = {{MIME_CTRL_SHUTDOWN, sizeof(MimeCtrlShutdown)}, 0, 0};
            if (payload && h.size >= sizeof(MimeIpcStop)) {
                const MimeIpcStop *stop = (const MimeIpcStop *)payload;
                msg.flags = stop->flags;
                msg.timeout_ms = stop->timeout_ms;
            }
            mime_vm_queue_ctrl(&g_vm, &msg, sizeof(msg));
        } else {
            mime_boot_note(MIME_BOOT_HOST_STOP, 0);
            mime_daemon_guest_halted(&g_vm, 0);
            mime_vm_request_stop(&g_vm, 0);
        }
        break;
    }
    case MIME_IPC_CONFIG:
        handle_config(fd, payload, h.size);
        close(fd);
        break;
    default:
        close(fd);
        break;
    }
    free(payload);
    return nullptr;
}

static void *accept_thread(void *arg)
{
    mime_set_thread_name("mime-ipc");
    for (;;) {
        int fd = accept(g_listen_fd, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
#ifdef SO_NOSIGPIPE
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        pthread_t t;
        pthread_create(&t, nullptr, client_thread, (void *)(intptr_t)fd);
        pthread_detach(t);
    }
    return nullptr;
}

/* MIME_DISPLAY_DPI sets the dpi the guest sees, to look at the controls at another scale. */
static void get_display(MimeDisplayInfo *info)
{
    mime_ui_get_display(info);
    const char *text = getenv("MIME_DISPLAY_DPI");
    long dpi = text ? strtol(text, nullptr, 10) : 0;
    if (dpi >= 96 && dpi <= 480)
        info->dpi = (uint32_t)dpi;
}

/* the layout keeps its generation going up across the copies, so the guest sees each change. */
static void get_keyboard(void)
{
    MimeKeyboardLayout layout;
    if (!g_vm.boot || !mime_ui_get_keyboard(&layout))
        return;
    layout.generation = g_vm.boot->keyboard.generation + 1;
    g_vm.boot->keyboard = layout;
    __atomic_thread_fence(__ATOMIC_RELEASE);
}

static void on_input(void *ctx, const MimeInputEvent *ev)
{
    if (ev->type == MIME_INPUT_KEYMAP)
        get_keyboard();
    /* the guest reads the new display from its boot information. */
    if (ev->type == MIME_INPUT_DISPLAY) {
        if (!g_vm.boot)
            return;
        get_display(&g_vm.boot->display);
        __atomic_thread_fence(__ATOMIC_RELEASE);
    }
    mime_vm_queue_input(&g_vm, ev);
}

/* camera changes and frames reach the guest as input notifications. */
static void on_camera(uint32_t kind, uint32_t stream)
{
    MimeInputEvent ev = {.type = MIME_INPUT_CAMERA, .flags = kind, .x = (int32_t)stream};
    mime_vm_queue_input(&g_vm, &ev);
}

static void on_signal(int sig)
{
    cleanup_files();
    _exit(128 + sig);
}

static void on_dump_signal(int sig)
{
    mime_vcpu_request_dump(&g_vm);
    mime_vm_raise_irq(&g_vm, MIME_IRQ_DUMP);
}

static void on_profile_signal(int sig) { mime_vcpu_toggle_profile(); }

#ifdef __linux__
/*
 * MIME_HOST_PROFILE selects an output file for host CPU-time samples. the timer samples the running thread's
 * instruction pointer and ID; exit writes samples and process mappings.
 */
#include <signal.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <ucontext.h>

#define HOST_PROFILE_MAX (4u << 20)
static uint64_t *g_host_ips;
static uint32_t *g_host_tids;
/* captures thread names while sampling because threads may exit before the dump. */
static struct {
    uint32_t tid;
    char name[16];
} g_host_names[512];
static uint32_t g_host_count;
static const char *g_host_profile;

static void on_host_sample(int sig, siginfo_t *info, void *context)
{
    uint32_t i = __atomic_fetch_add(&g_host_count, 1, __ATOMIC_RELAXED);
    if (i >= HOST_PROFILE_MAX)
        return;
#if defined(__x86_64__)
    const ucontext_t *uc = context;
    g_host_ips[i] = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
    const ucontext_t *uc = context;
    g_host_ips[i] = (uint64_t)uc->uc_mcontext.pc;
#endif
    uint32_t tid = (uint32_t)syscall(SYS_gettid);
    g_host_tids[i] = tid;
    uint32_t slot = tid % 512;
    if (g_host_names[slot].tid != tid) {
        g_host_names[slot].tid = tid;
        prctl(PR_GET_NAME, g_host_names[slot].name);
    }
}

static void host_profile_dump(void)
{
    FILE *out = fopen(g_host_profile, "w");
    if (!out)
        return;
    FILE *maps = fopen("/proc/self/maps", "r");
    char line[1024];
    while (maps && fgets(line, sizeof(line), maps))
        fprintf(out, "MAP %s", line);
    if (maps)
        fclose(maps);
    uint32_t n = MIME_MIN(g_host_count, HOST_PROFILE_MAX);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t slot = g_host_tids[i] % 512;
        const char *comm = g_host_names[slot].tid == g_host_tids[i] && g_host_names[slot].name[0] ? g_host_names[slot].name : "?";
        fprintf(out, "S %s %llx\n", comm, (unsigned long long)g_host_ips[i]);
    }
    fclose(out);
}

static void host_profile_start(void)
{
    g_host_profile = getenv("MIME_HOST_PROFILE");
    if (!g_host_profile || !*g_host_profile)
        return;
    g_host_ips = calloc(HOST_PROFILE_MAX, sizeof(*g_host_ips));
    g_host_tids = calloc(HOST_PROFILE_MAX, sizeof(*g_host_tids));
    if (!g_host_ips || !g_host_tids)
        return;
    struct sigaction sa = {};
    sa.sa_sigaction = on_host_sample;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGRTMIN + 3, &sa, nullptr);
    struct sigevent ev = {};
    ev.sigev_notify = SIGEV_SIGNAL;
    ev.sigev_signo = SIGRTMIN + 3;
    timer_t timer;
    if (timer_create(CLOCK_PROCESS_CPUTIME_ID, &ev, &timer) != 0)
        return;
    struct itimerspec spec = {{0, 500000}, {0, 500000}};
    timer_settime(timer, 0, &spec, nullptr);
    atexit(host_profile_dump);
}
#else
static void host_profile_start(void) {}
#endif

static bool listen_socket(const MimePaths *paths)
{
    unlink(paths->socket);
    g_listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (g_listen_fd < 0)
        return false;
    struct sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    mime_strlcpy(addr.sun_path, paths->socket, sizeof(addr.sun_path));
    if (bind(g_listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(g_listen_fd, 16) != 0) {
        mime_error("cannot listen on %s: %s", paths->socket, strerror(errno));
        return false;
    }
    return true;
}

/*
 * logs a faulting thread's instruction pointer and frames for llvm-symbolizer, then terminates normally for the
 * signal. the handler's own backtrace would stop at the signal frame.
 */
static void on_fatal_signal(int sig, siginfo_t *info, void *context)
{
#ifdef __linux__
    /* replaces a mapped page with zeros if its backing file was truncated. */
    if (sig == SIGBUS && info && mime_window_bus_fault(info->si_addr))
        return;
#endif
    static const char head[] = "mime-vmm: fatal signal, backtrace:\n";
    write(STDERR_FILENO, head, sizeof(head) - 1);
#ifdef __linux__
    char thread[32] = "thread ";
    prctl(PR_GET_NAME, thread + 7, 0, 0, 0);
    size_t length = strlen(thread);
    thread[length++] = '\n';
    write(STDERR_FILENO, thread, length);
#endif
    void *frames[64];
    int count = 0;
#if defined(__linux__) && defined(__x86_64__)
    const ucontext_t *uc = context;
    frames[count++] = (void *)uc->uc_mcontext.gregs[REG_RIP];
    void **frame = (void **)uc->uc_mcontext.gregs[REG_RBP];
    uintptr_t floor = (uintptr_t)uc->uc_mcontext.gregs[REG_RSP];
    /* no frame pointers in this build: the words on the stack include the return addresses. */
    for (int i = 0; i < 60 && count < 62; i++)
        frames[count++] = ((void **)floor)[i];
    while (count < 64 && frame && ((uintptr_t)frame & 7) == 0 && (uintptr_t)frame >= floor &&
           (uintptr_t)frame - floor < (16u << 20)) {
        frames[count++] = frame[1];
        floor = (uintptr_t)frame + 8;
        frame = (void **)frame[0];
    }
#elif defined(__linux__) && defined(__aarch64__)
    const ucontext_t *uc = context;
    frames[count++] = (void *)uc->uc_mcontext.pc;
    void **frame = (void **)uc->uc_mcontext.regs[29];
    uintptr_t floor = (uintptr_t)uc->uc_mcontext.sp;
    while (count < 64 && frame && ((uintptr_t)frame & 7) == 0 && (uintptr_t)frame >= floor &&
           (uintptr_t)frame - floor < (16u << 20)) {
        frames[count++] = frame[1];
        floor = (uintptr_t)frame + 8;
        frame = (void **)frame[0];
    }
#else
    count = backtrace(frames, 64);
#endif
    backtrace_symbols_fd(frames, count, STDERR_FILENO);
    signal(sig, SIG_DFL);
    raise(sig);
}

int mime_vmm_main(const MimePaths *paths, int lock_fd)
{
    g_paths = paths;
    g_start_ns = mime_now_ns();
    mime_log_set_prefix("mime-vmm");
    if (getenv("MIME_DEBUG"))
        mime_log_set_level(MIME_LOG_DEBUG);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGUSR1, on_dump_signal); /* kill -USR1 dumps the vcpu state to the log. */
    signal(SIGPROF, on_profile_signal); /* kill -PROF starts and stops the profiler. */
    host_profile_start();
    {
        /* loaded now, as the handler cannot load libgcc. */
        void *frame;
        backtrace(&frame, 1);
    }
    static constexpr int fatal[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    for (size_t i = 0; i < sizeof(fatal) / sizeof(fatal[0]); i++) {
        struct sigaction action = {};
        action.sa_sigaction = on_fatal_signal;
        action.sa_flags = SA_SIGINFO;
        sigaction(fatal[i], &action, nullptr);
    }
    /* every guest file handle and file window holds a descriptor. */
    struct rlimit files;
    if (getrlimit(RLIMIT_NOFILE, &files) == 0) {
#ifdef __APPLE__
        /* programs like Steam's downloader keep thousands of files open, past OPEN_MAX: macOS allows its per process limit. */
        int per_process = 0;
        size_t size = sizeof(per_process);
        files.rlim_cur = MIME_MIN(files.rlim_max, (rlim_t)OPEN_MAX);
        if (sysctlbyname("kern.maxfilesperproc", &per_process, &size, nullptr, 0) == 0 && per_process > OPEN_MAX) {
            struct rlimit wide = {MIME_MIN(files.rlim_max, (rlim_t)per_process), files.rlim_max};
            if (setrlimit(RLIMIT_NOFILE, &wide) == 0)
                files = wide;
        }
#else
        files.rlim_cur = files.rlim_max;
#endif
        setrlimit(RLIMIT_NOFILE, &files);
        /*
         * growing Linux's descriptor table after threads start requires an RCU grace period that stalls all opens
         * and closes for several milliseconds. preallocate it while single-threaded to avoid repeated stalls.
         */
        int wide = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, (int)MIME_MIN(files.rlim_cur - 1, (rlim_t)65535));
        if (wide >= 0)
            close(wide);
    }

#ifdef __linux__
    /* should the host run out of memory anyway, the kernel ends the machine before the desktop and its programs. */
    int oom = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    if (oom >= 0) {
        if (write(oom, "500", 3) != 3)
            mime_info("cannot raise the machine's oom score");
        close(oom);
    }
#endif

    if (!mime_paths_ensure(paths) || !listen_socket(paths))
        return 1;
    char pid[32];
    int n = snprintf(pid, sizeof(pid), "%d\n", (int)getpid());
    mime_write_file(paths->pidfile, pid, (size_t)n);
    mime_instance_publish(lock_fd, paths);
    atexit(cleanup_files);

    mime_boot_begin(paths->state);
    mime_audio_prepare();
    if (!mime_vm_create(&g_vm, paths, mime_vm_default_ram()))
        goto startup_failed;
    uint64_t created_ns = mime_now_ns();

    /* no program runs without microsoft's copies of the system files, which mime setup gets, see host/genuine.c. */
    if (!mime_genuine_open_all(&g_vm))
        goto startup_failed;
    mime_fs_drives_start(&g_vm);

    if (!mime_vm_load_kernel(&g_vm))
        goto startup_failed;
    /* scans cameras concurrently with guest boot. */
    mime_camera_init(on_camera);
    if (!mime_vm_start(&g_vm))
        goto startup_failed;
    mime_memory_monitor_start(&g_vm);
    uint64_t started_ns = mime_now_ns();

    /*
     * connects to the desktop during guest boot; the guest window manager waits for display initialization before
     * finishing.
     */
    mime_ui_init(on_input, nullptr);
    mime_ui_desktop_start(g_paths);
    uint64_t ui_ns = mime_now_ns();
    /*
     * overlaps the driver's roughly 200 ms startup with guest boot and application startup. begin after loading
     * desktop libraries to avoid the driver's 15 ms loader lock delay.
     */
    mime_vk_warm_up();
    get_display(&g_vm.boot->display);
    get_keyboard();
    g_vm.boot->wheel_lines = mime_ui_wheel_lines();
    __atomic_store_n(&g_vm.boot->display_ready, 1, __ATOMIC_RELEASE);
    mime_info("display %ux%u at %u dpi", g_vm.boot->display.width, g_vm.boot->display.height,
              g_vm.boot->display.dpi);
    mime_info("startup: machine %llu us, kernel and processors %llu us, display %llu us while the guest boots",
              (unsigned long long)((created_ns - g_start_ns) / 1000), (unsigned long long)((started_ns - created_ns) / 1000),
              (unsigned long long)((ui_ns - started_ns) / 1000));

    pthread_t t;
    pthread_create(&t, nullptr, accept_thread, nullptr);
    pthread_detach(t);

    mime_ui_run();
    mime_vm_shutdown(&g_vm);
    if (g_vm.restart) {
        /* the files of the new machine are not this one's to remove on exit. */
        g_paths = nullptr;
        setenv(RESTARTED_ENV, g_vm.restart_by, 1);
        if (mime_instance_launch(paths, lock_fd) < 0)
            mime_error("the machine did not start again");
    }
    return g_vm.exit_code;

startup_failed:
    mime_boot_note(MIME_BOOT_FAILED, 0);
    return 1;
}
