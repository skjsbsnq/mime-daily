#include "ui_internal.h"
#include "desktop_file.h"
#include "../ui/web_url.h"

#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define ENTRY_PREFIX "mime-protocol-"
#define ENTRY_MARK "\nX-Mime-Protocol=true\n"
#define SCHEME_CHARS 40

typedef struct Protocols {
    uint32_t count;
    bool full; /* the guest had more than the list holds, so an entry that is not in it may still be answered. */
    char scheme[MIME_PROTOCOLS][SCHEME_CHARS];
    char program[MIME_PROTOCOLS][MIME_PATH_MAX]; /* the guest path of the program that answers. */
    char name[MIME_PROTOCOLS][200];
    struct Protocols *all;
} Protocols;

#define SHELL_JOBS 8
#define SHELL_JOB_NS (25ull * 1000000000)
#define SHELL_RESULT_NS (60ull * 1000000000)

typedef struct {
    uint64_t id, deadline, completed, status;
    uint32_t op, pid;
    void *data;
} ShellJob;

static ShellJob g_jobs[SHELL_JOBS];
static uint64_t g_job_id;
static bool g_started[2];
static bool g_refresh_cache; /* protocol worker only */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_jobs_ready = PTHREAD_COND_INITIALIZER;

/* A launcher can hand off to a foreground browser. Reap it when it exits and
 * cap outstanding launches without terminating a browser on a timeout. */
static pid_t g_launchers[SHELL_JOBS]; /* URL worker only */

static unsigned reap_browsers(void)
{
    unsigned pending = 0;
    for (size_t i = 0; i < SHELL_JOBS; i++) {
        pid_t pid = g_launchers[i];
        if (!pid)
            continue;
        pid_t result = waitpid(pid, nullptr, WNOHANG);
        if (result == pid || (result < 0 && errno == ECHILD))
            g_launchers[i] = 0;
        else
            pending++;
    }
    return pending;
}

/* A tool must exit successfully before the desktop request is accepted. Limit
 * all commands in one request to the same deadline, including output reads. */
static uint64_t run_tool(char *const argv[], char *out, size_t size, uint64_t deadline, bool browser)
{
    if (mime_now_ns() >= deadline)
        return MIME_HC_STATUS_TIMEOUT;
    int fds[2] = {-1, -1};
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    int error = posix_spawn_file_actions_init(&actions);
    if (error)
        return MIME_HC_STATUS_IO_ERROR;
    error = posix_spawnattr_init(&attr);
    if (error) {
        posix_spawn_file_actions_destroy(&actions);
        return MIME_HC_STATUS_IO_ERROR;
    }
    error = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    if (!error)
        error = posix_spawnattr_setpgroup(&attr, 0);
    if (!error && out) {
        if (pipe2(fds, O_CLOEXEC) < 0 || fcntl(fds[0], F_SETFL, O_NONBLOCK) < 0)
            error = errno;
        if (!error)
            error = posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    }
    pid_t pid;
    if (!error)
        error = posix_spawnp(&pid, argv[0], &actions, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    if (fds[1] >= 0)
        close(fds[1]);
    if (error) {
        if (fds[0] >= 0)
            close(fds[0]);
        mime_warn("url: %s did not start: %s", argv[0], strerror(error));
        if (error == ENOENT)
            return MIME_HC_STATUS_NOT_FOUND;
        if (error == EACCES)
            return MIME_HC_STATUS_ACCESS_DENIED;
        return error == ENOMEM || error == EAGAIN ? MIME_HC_STATUS_NO_MEMORY : MIME_HC_STATUS_IO_ERROR;
    }

    size_t used = 0;
    uint64_t result = MIME_HC_STATUS_IO_ERROR;
    for (;;) {
        uint64_t now = mime_now_ns();
        if (now >= deadline) {
            result = MIME_HC_STATUS_TIMEOUT;
            break;
        }
        if (fds[0] >= 0) {
            char chunk[256];
            ssize_t n = read(fds[0], chunk, sizeof(chunk));
            if (n > 0) {
                if ((size_t)n > size - 1 - used || memchr(chunk, 0, n))
                    break;
                memcpy(out + used, chunk, n);
                used += n;
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            if (n == 0) {
                close(fds[0]);
                fds[0] = -1;
            } else if (errno != EAGAIN) {
                break;
            }
        } else {
            int status;
            pid_t waited = waitpid(pid, &status, WNOHANG);
            if (waited == pid) {
                if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
                    result = MIME_HC_STATUS_OK;
                pid = -1;
                break;
            }
            if (waited < 0 && errno != EINTR) {
                pid = -1;
                break;
            }
        }
        struct pollfd input = {.fd = fds[0], .events = POLLIN};
        uint64_t remaining_ms = (deadline - now + 999999) / 1000000;
        poll(&input, 1, remaining_ms < 20 ? (int)remaining_ms : 20);
    }
    if (fds[0] >= 0)
        close(fds[0]);
    if (pid > 0) {
        if (browser) {
            for (size_t i = 0; i < SHELL_JOBS; i++)
                if (!g_launchers[i]) {
                    g_launchers[i] = pid;
                    break;
                }
        } else {
            kill(-pid, SIGKILL);
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
        }
    }
    if (out) {
        while (used && (out[used - 1] == '\n' || out[used - 1] == '\r'))
            used--;
        out[used] = 0;
    }
    if (result != MIME_HC_STATUS_OK)
        mime_warn("url: %s did not complete successfully", argv[0]);
    return result;
}

static uint64_t open_url(const MimeShellUrl *url, uint64_t deadline)
{
    size_t length = mime_web_url_length(url);
    if (!length)
        return MIME_HC_STATUS_INVALID;
    if (reap_browsers() >= SHELL_JOBS)
        return MIME_HC_STATUS_BUSY;
    char text[sizeof(url->url) / sizeof(url->url[0]) * 3 + 1];
    mime_utf16_to_utf8(text, sizeof(text), url->url, length);
    /* GIO returns when the desktop accepts the launch. Some xdg-open
     * backends run the browser in the foreground for its entire lifetime. */
    char *gio[] = {"gio", "open", text, nullptr};
    uint64_t status = run_tool(gio, nullptr, 0, deadline, true);
    if (status != MIME_HC_STATUS_NOT_FOUND)
        return status;
    char *xdg[] = {"xdg-open", text, nullptr};
    return run_tool(xdg, nullptr, 0, deadline, true);
}

/* the schemes the desktop and its browser keep: a guest program does not take them over. */
static bool reserved(const char *scheme)
{
    static const char *const names[] = {"http", "https", "file", "ftp", "mailto", "about", "data", "blob",
                                        "javascript", "view-source", "ws", "wss", "tel", "sms"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!strcmp(scheme, names[i]))
            return true;
    return false;
}

static bool valid(const char *scheme)
{
    size_t n = 0;
    for (; scheme[n]; n++) {
        char c = scheme[n];
        if (!(c >= 'a' && c <= 'z') && !(n && ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')))
            return false;
    }
    return n >= 2;
}

static bool listed(const Protocols *p, const char *scheme)
{
    for (uint32_t i = 0; i < p->count; i++)
        if (!strcmp(p->scheme[i], scheme))
            return true;
    return false;
}

/* true when the entry was written or changed. */
/* the name is what the browser asks to open the address with, so it is the program's own when it has one. */
static int write_entry(int dir, const char *exe, const char *scheme, const char *name)
{
    char exec[MIME_PATH_MAX * 2 + 16] = "", text[MIME_PATH_MAX * 6], fallback[SCHEME_CHARS + 32], clean[200];
    mime_desktop_argument(exec, sizeof(exec), exe);
    size_t c = 0;
    for (const char *p = name; *p && c + 1 < sizeof(clean); p++)
        if ((unsigned char)*p >= 0x20 && *p != '\\' && *p != 0x7F)
            clean[c++] = *p;
    clean[c] = 0;
    snprintf(fallback, sizeof(fallback), "Mime (%s links)", scheme);
    char id[128], alias[160], marker[160];
    snprintf(id, sizeof(id), ENTRY_PREFIX "%s.desktop", scheme);
    snprintf(alias, sizeof(alias), MIME_DESKTOP_NAMESPACE "%s", id);
    snprintf(marker, sizeof(marker), "\nX-Mime-ProtocolAliasFor=%s\n", id);
    FILE *stream = fmemopen(text, sizeof(text), "w");
    if (!stream)
        return -1;
    fprintf(stream, "[Desktop Entry]\nType=Application\nVersion=1.1\nName=%s\nExec=", clean[0] ? clean : fallback);
    desktop_escape_value(stream, exec);
    fputs(" run %u\nTerminal=false\nNoDisplay=true", stream);
    long n = ftell(stream);
    bool ok = !ferror(stream);
    if (fclose(stream) != 0 || !ok || n < 0 || (size_t)n >= sizeof(text))
        return -1;
    size_t remaining = sizeof(text) - n;
    int tail = snprintf(text + n, remaining, "\nMimeType=x-scheme-handler/%s;" ENTRY_MARK, scheme);
    if (tail < 0 || (size_t)tail >= remaining)
        return -1;
    int result = desktop_publish(dir, id, ENTRY_MARK, text);
    if (result >= 0 && strlen(marker) < remaining) {
        strcpy(text + n, marker);
        int published = desktop_publish(dir, alias, marker, text);
        if (published < 0)
            mime_warn("url: cannot publish compatibility ID for %s", id);
        else
            result |= published;
    }
    return result;
}

/* -1 on a failed query: preserve the previous registration until a complete refresh. */
static int ours(int dir, const char *scheme, uint64_t deadline, bool *found, bool *hidden)
{
    char type[SCHEME_CHARS + 32], handler[256];
    snprintf(type, sizeof(type), "x-scheme-handler/%s", scheme);
    char *argv[] = {"xdg-mime", "query", "default", type, nullptr};
    if (run_tool(argv, handler, sizeof(handler), deadline, false) != MIME_HC_STATUS_OK)
        return -1;
    *found = handler[0] != 0;
    if (!*found)
        return true;
    size_t length = strlen(handler);
    if (length <= 8 || strcmp(handler + length - 8, ".desktop") ||
        strpbrk(handler, "/\r\n"))
        return -1;
    if (!strncmp(handler, MIME_DESKTOP_NAMESPACE, sizeof(MIME_DESKTOP_NAMESPACE) - 1)) {
        const char *base = handler + sizeof(MIME_DESKTOP_NAMESPACE) - 1;
        char marker[320];
        snprintf(marker, sizeof(marker), "\nX-Mime-ProtocolAliasFor=%s\n", base);
        if (desktop_existing(dir, handler, marker, nullptr) == 1) {
            if (hidden)
                *hidden = true;
            return true;
        }
        snprintf(marker, sizeof(marker), "\nX-Mime-AliasFor=%s\n", base);
        return desktop_existing(dir, handler, marker, nullptr) == 1;
    }
    if (desktop_existing(dir, handler, ENTRY_MARK, nullptr) == 1) {
        if (hidden)
            *hidden = true;
        return true;
    }
    return desktop_existing(dir, handler, MIME_MANAGED_MARK, nullptr) == 1;
}

/*
 * an entry of the applications directory that names the scheme as its type makes mime the program the desktop opens
 * such an address with. a scheme that a program of the host answers is left to it. with the shortcuts of the guest
 * exported, the scheme goes on the entry of its program, which has a name and an icon to show. the hidden entry is
 * for what is left: the shortcuts are not exported, or the program has none.
 */
static uint64_t publish_protocols(Protocols *p, uint64_t deadline)
{
    uint64_t status = MIME_HC_STATUS_IO_ERROR;
    char data[MIME_PATH_MAX], dir[MIME_PATH_MAX + 16], exe[MIME_PATH_MAX];
    mime_desktop_data(data, sizeof(data));
    snprintf(dir, sizeof(dir), "%s/applications", data);
    int fd = -1;
    if (mime_desktop_exe(exe, sizeof(exe)) && mime_mkdir_p(dir, 0755)) {
        fd = desktop_directory(dir);
        if (fd < 0)
            goto done;
        uint32_t kept = 0;
        bool preserve_hidden[MIME_PROTOCOLS] = {};
        for (uint32_t i = 0; i < p->count; i++) {
            bool found;
            int owned = ours(fd, p->scheme[i], deadline, &found, &preserve_hidden[kept]);
            if (owned < 0)
                goto done;
            if (owned) {
                if (kept != i) {
                    memcpy(p->scheme[kept], p->scheme[i], sizeof(p->scheme[0]));
                    memcpy(p->program[kept], p->program[i], sizeof(p->program[0]));
                    memcpy(p->name[kept], p->name[i], sizeof(p->name[0]));
                }
                kept++;
            }
        }
        p->count = kept;
        bool taken[MIME_PROTOCOLS];
        bool changed = mime_desktop_protocols(p->count, p->scheme, p->program,
                                              p->full ? p->all->scheme : nullptr, p->all->count, taken);
        char registered[MIME_PROTOCOLS][SCHEME_CHARS];
        memcpy(registered, p->scheme, p->count * sizeof(*registered));
        uint32_t registered_count = p->count;
        bool published = true;
        uint32_t hidden = 0;
        for (uint32_t i = 0; i < p->count; i++) {
            if (taken[i] && !preserve_hidden[i])
                continue;
            int result = write_entry(fd, exe, p->scheme[i], p->name[i]);
            if (result < 0) {
                mime_warn("url: cannot publish desktop entry for %s", p->scheme[i]);
                published = false;
            }
            changed |= result > 0;
            if (hidden != i)
                memcpy(p->scheme[hidden], p->scheme[i], sizeof(p->scheme[0]));
            hidden++;
        }
        p->count = hidden;
        int scan = dup(fd);
        DIR *d = scan < 0 ? nullptr : fdopendir(scan);
        if (!d && scan >= 0)
            close(scan);
        while (d) {
            errno = 0;
            struct dirent *e = readdir(d);
            if (!e) {
                published &= errno == 0;
                break;
            }
            bool alias = !strncmp(e->d_name, MIME_DESKTOP_NAMESPACE, sizeof(MIME_DESKTOP_NAMESPACE) - 1);
            const char *base = alias ? e->d_name + sizeof(MIME_DESKTOP_NAMESPACE) - 1 : e->d_name;
            size_t n = strlen(base), prefix = sizeof(ENTRY_PREFIX) - 1;
            char scheme[SCHEME_CHARS], marker[160];
            if (n <= prefix + 8 || n - prefix - 8 >= sizeof(scheme) || strncmp(base, ENTRY_PREFIX, prefix) ||
                strcmp(base + n - 8, ".desktop"))
                continue;
            memcpy(scheme, base + prefix, n - prefix - 8);
            scheme[n - prefix - 8] = 0;
            if (listed(p, scheme) || (p->full && !listed(p->all, scheme)))
                continue;
            if (alias)
                snprintf(marker, sizeof(marker), "\nX-Mime-ProtocolAliasFor=%s\n", base);
            else
                mime_strlcpy(marker, ENTRY_MARK, sizeof(marker));
            if (alias) {
                if (desktop_alias_owned(fd, e->d_name, e->d_name)) {
                    int removed = desktop_remove_alias(fd, e->d_name, marker);
                    changed |= removed > 0;
                    published &= removed >= 0;
                }
            } else if (desktop_existing(fd, e->d_name, marker, nullptr) == 1) {
                bool removed = unlinkat(fd, e->d_name, 0) == 0;
                changed |= removed;
                published &= removed;
            }
        }
        if (!d || closedir(d) < 0)
            published = false;
        if (changed || g_refresh_cache) {
            char *argv[] = {"update-desktop-database", dir, nullptr};
            g_refresh_cache = run_tool(argv, nullptr, 0, deadline, false) != MIME_HC_STATUS_OK;
            if (g_refresh_cache)
                published = false;
        }
        for (uint32_t i = 0; published && i < registered_count; i++) {
            bool found;
            published = ours(fd, registered[i], deadline, &found, nullptr) == 1 && found;
            if (!published)
                mime_warn("url: desktop has no usable Mime handler for %s", registered[i]);
        }
        if (published)
            status = MIME_HC_STATUS_OK;
    }
done:
    if (fd >= 0)
        close(fd);
    free(p->all);
    return mime_now_ns() >= deadline ? MIME_HC_STATUS_TIMEOUT : status;
}

static uint64_t refresh_protocols(const MimeShellProtocols *protocols, uint64_t deadline)
{
    Protocols *p = calloc(1, sizeof(*p));
    if (!p)
        return MIME_HC_STATUS_NO_MEMORY;
    uint32_t count = protocols->count < MIME_PROTOCOLS ? protocols->count : MIME_PROTOCOLS;
    for (uint32_t i = 0; i < count; i++) {
        char scheme[SCHEME_CHARS * 3];
        mime_utf16_to_utf8(scheme, sizeof(scheme), protocols->scheme[i], SCHEME_CHARS);
        if (strlen(scheme) < SCHEME_CHARS && valid(scheme) && !reserved(scheme) && !listed(p, scheme)) {
            mime_utf16_to_utf8(p->program[p->count], sizeof(p->program[0]), protocols->program[i],
                               sizeof(protocols->program[0]) / sizeof(protocols->program[0][0]));
            mime_utf16_to_utf8(p->name[p->count], sizeof(p->name[0]), protocols->name[i],
                               sizeof(protocols->name[0]) / sizeof(protocols->name[0][0]));
            mime_strlcpy(p->scheme[p->count++], scheme, SCHEME_CHARS);
        }
    }
    p->full = protocols->count >= MIME_PROTOCOLS;
    /* the list as the guest gave it, which the thread narrows to the schemes that keep a hidden entry. */
    p->all = malloc(sizeof(*p));
    if (!p->all) {
        free(p);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    memcpy(p->all, p, sizeof(*p));
    uint64_t status = publish_protocols(p, deadline);
    free(p);
    return status;
}

static void *shell_worker(void *arg)
{
    uint32_t op = (uintptr_t)arg;
    pthread_mutex_lock(&g_lock);
    for (;;) {
        ShellJob *job = nullptr;
        for (size_t i = 0; i < SHELL_JOBS; i++)
            if (g_jobs[i].data && g_jobs[i].op == op && (!job || g_jobs[i].id < job->id))
                job = &g_jobs[i];
        if (!job) {
            if (op == MIME_SHELL_URL && reap_browsers()) {
                struct timespec next;
                clock_gettime(CLOCK_REALTIME, &next);
                next.tv_sec++;
                pthread_cond_timedwait(&g_jobs_ready, &g_lock, &next);
            } else {
                pthread_cond_wait(&g_jobs_ready, &g_lock);
            }
            continue;
        }
        pthread_mutex_unlock(&g_lock);
        uint64_t status = mime_now_ns() >= job->deadline ? MIME_HC_STATUS_TIMEOUT :
                          op == MIME_SHELL_URL ? open_url(job->data, job->deadline) :
                          refresh_protocols(job->data, job->deadline);
        pthread_mutex_lock(&g_lock);
        free(job->data);
        job->data = nullptr;
        job->status = status;
        job->completed = mime_now_ns();
    }
}

uint64_t mime_ui_web_command(const void *command, uint32_t op, uint32_t pid, size_t size, uint64_t *value)
{
    if (op == MIME_SHELL_URL && !mime_web_url_length(command))
        return MIME_HC_STATUS_INVALID;
    if (op == MIME_SHELL_PROTOCOLS) {
        const MimePaths *paths = mime_daemon_paths();
        if (!paths || !mime_desktop_setting(paths, "protocols", "MIME_DESKTOP_PROTOCOLS", true))
            return MIME_HC_STATUS_UNSUPPORTED;
    }
    unsigned lane = op == MIME_SHELL_URL ? 0 : 1;
    pthread_mutex_lock(&g_lock);
    uint64_t now = mime_now_ns();
    ShellJob *slot = nullptr;
    for (size_t i = 0; i < SHELL_JOBS; i++)
        if (!g_jobs[i].id || (g_jobs[i].completed && now - g_jobs[i].completed >= SHELL_RESULT_NS)) {
            slot = &g_jobs[i];
            break;
        }
    uint64_t status = MIME_HC_STATUS_BUSY;
    if (slot) {
        if (!g_started[lane]) {
            pthread_t thread;
            if (pthread_create(&thread, nullptr, shell_worker, (void *)(uintptr_t)op) == 0) {
                pthread_detach(thread);
                g_started[lane] = true;
            }
        }
        void *copy = g_started[lane] ? malloc(size) : nullptr;
        if (copy) {
            memcpy(copy, command, size);
            if (!++g_job_id)
                ++g_job_id;
            *slot = (ShellJob){.id = g_job_id, .deadline = now + SHELL_JOB_NS,
                               .op = op, .pid = pid, .data = copy};
            *value = slot->id;
            pthread_cond_broadcast(&g_jobs_ready);
            status = MIME_HC_STATUS_OK;
        } else {
            status = MIME_HC_STATUS_NO_MEMORY;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return status;
}

uint64_t mime_ui_web_result(const MimeShellResult *request, uint64_t *value)
{
    uint64_t status = MIME_HC_STATUS_NOT_FOUND;
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < SHELL_JOBS; i++) {
        ShellJob *job = &g_jobs[i];
        if (!job->id || job->id != request->id || job->pid != request->process_id)
            continue;
        if (job->completed) {
            *value = job->status;
            *job = (ShellJob){};
            status = MIME_HC_STATUS_OK;
        } else {
            status = MIME_HC_STATUS_BUSY;
        }
        break;
    }
    pthread_mutex_unlock(&g_lock);
    return status;
}
