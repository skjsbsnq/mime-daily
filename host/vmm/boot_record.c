#include "boot_record.h"
#include "../mime_host.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

/* The daemon owns the per-user instance lock for its lifetime. Both supported hosts use little endian.
 * Driver identities are hashes of the service name. A stop request and an observed halt are independent. */
typedef struct BootSummary {
    uint32_t generation, accepted, terminal, force_requested;
    uint32_t highwater, snapshot_result, last_done, last_failed;
    uint64_t reserved, completed_name, failed_name;
} BootSummary;

typedef struct BootAttempt {
    uint64_t identity;
    uint32_t id, reserved;
} BootAttempt;

typedef struct BootDetails {
    BootSummary summary;
    BootAttempt active[32];
    uint32_t untracked, shutdown_status;
} BootDetails;

enum BootTerminal { BOOT_CLEAN = 1, BOOT_FAILED, BOOT_HOST_STOP, BOOT_GUEST_HALT_ERROR };

typedef struct BootFile {
    uint32_t version, checksum;
    BootDetails current, previous;
} BootFile;
_Static_assert(sizeof(BootFile) == 1160, "version 2 boot record");

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int directory = -1;
static BootFile history;
/* The guest VFS exposes the directory's entries and explicit guest metadata
 * attributes. It has no operation on this host-owned attribute. Keeping
 * history on the directory inode also makes it independent of file aliases. */
static const char record_attribute[] = "user.mime.boot-record";
static uint64_t publication_ns;
static unsigned publications;

/* Freeze the backing directory's ancestry before starting the guest. */
static struct { dev_t device; ino_t inode; } protected_dirs[MIME_PATH_MAX / 2];
static size_t protected_count;

static bool protect_directories(const char *path)
{
    char canonical[MIME_PATH_MAX];
    char *resolved = realpath(path, nullptr);
    if (!resolved)
        return false;
    bool valid = strlen(resolved) < sizeof(canonical) && !strcmp(resolved, path);
    if (valid)
        memcpy(canonical, resolved, strlen(resolved) + 1);
    free(resolved);
    if (!valid)
        return false;
    for (;;) {
        struct stat st;
        if (protected_count == MIME_ARRAY_COUNT(protected_dirs) || lstat(canonical, &st) || !S_ISDIR(st.st_mode))
            return false;
        if (!protected_count) {
            struct stat opened;
            if (fstat(directory, &opened) || opened.st_dev != st.st_dev || opened.st_ino != st.st_ino)
                return false;
        }
        protected_dirs[protected_count].device = st.st_dev;
        protected_dirs[protected_count++].inode = st.st_ino;
        char *slash = strrchr(canonical, '/');
        if (slash == canonical)
            return true;
        *slash = 0;
    }
}

bool mime_boot_directory_protected(const struct stat *st)
{
    if (S_ISDIR(st->st_mode))
        for (size_t i = 0; i < protected_count; i++)
            if (st->st_dev == protected_dirs[i].device && st->st_ino == protected_dirs[i].inode)
                return true;
    return false;
}

static uint32_t checksum(const void *payload, size_t size)
{
    const uint8_t *p = payload;
    uint32_t sum = 2166136261u;
    for (size_t i = 0; i < size; i++)
        sum = (sum ^ p[i]) * 16777619u;
    return sum;
}

static ssize_t read_record(void *buffer, size_t size)
{
#ifdef __APPLE__
    return fgetxattr(directory, record_attribute, buffer, size, 0, 0);
#else
    return fgetxattr(directory, record_attribute, buffer, size);
#endif
}

static bool read_history(BootFile *file)
{
    ssize_t length = read_record(file, sizeof(*file));
#ifdef __APPLE__
    if (length < 0 && errno == ENOATTR)
#else
    if (length < 0 && errno == ENODATA)
#endif
        return true;
    return length == sizeof(*file) && file->version == 2 &&
           file->checksum == checksum((const uint8_t *)file + 8, sizeof(*file) - 8) &&
           file->current.summary.generation &&
           file->current.summary.generation - 1 == file->previous.summary.generation;
}

static bool publish(BootFile *next)
{
    uint64_t started = mime_now_ns();
    next->checksum = checksum((const uint8_t *)next + 8, sizeof(*next) - 8);
#ifdef __APPLE__
    int wrote = fsetxattr(directory, record_attribute, next, sizeof(*next), 0, 0);
#else
    int wrote = fsetxattr(directory, record_attribute, next, sizeof(*next), 0);
#endif
    int synced = -1;
    if (wrote == 0)
        do {
            synced = fsync(directory);
        } while (synced && errno == EINTR);
    publication_ns += mime_now_ns() - started;
    ++publications;
    if (wrote || synced) {
        mime_warn("boot record publication failed: %s", strerror(errno));
        close(directory);
        directory = -1;
        return false;
    }
    history = *next;
    return true;
}

void mime_boot_begin(const char *state_dir)
{
    pthread_mutex_lock(&lock);
    directory = open(state_dir, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY);
    BootFile next = {};
    struct stat st;
    if (directory < 0 || fstat(directory, &st) || st.st_uid != geteuid() || (st.st_mode & 0022) ||
        !protect_directories(state_dir) || !read_history(&next) || next.current.summary.generation == UINT32_MAX) {
        if (directory >= 0)
            close(directory);
        directory = -1;
        mime_warn("boot diagnostics unavailable in the VM state directory");
    } else {
        BootSummary *last = &next.current.summary;
        if (last->generation && (last->terminal != BOOT_CLEAN || last->last_failed || next.current.untracked ||
                                 next.current.shutdown_status || last->force_requested)) {
            mime_info("previous boot %u: accepted=%u terminal=%u force-request=%u snapshots=%u "
                      "shutdown-status=%08x failed=%u/%llx untracked=%u", last->generation, last->accepted,
                      last->terminal, last->force_requested, last->snapshot_result, next.current.shutdown_status,
                      last->last_failed, (unsigned long long)last->failed_name, next.current.untracked);
            for (unsigned i = 0; i < MIME_ARRAY_COUNT(next.current.active); i++) {
                BootAttempt attempt = next.current.active[i];
                if (attempt.id)
                    mime_info("unfinished driver attempt %u/%llx", attempt.id, (unsigned long long)attempt.identity);
            }
        }
        next.version = 2;
        next.previous = next.current;
        next.current = (BootDetails){.summary.generation = next.previous.summary.generation + 1};
        publish(&next);
    }
    pthread_mutex_unlock(&lock);
}

uint64_t mime_boot_note(enum MimeBootEvent event, uint64_t argument)
{
    uint64_t token = 0;
    pthread_mutex_lock(&lock);
    if (directory < 0 || (history.current.summary.terminal && event != MIME_BOOT_FORCE_SNAPSHOT))
        goto done;
    BootFile next = history;
    BootSummary *s = &next.current.summary;
    switch (event) {
    case MIME_BOOT_READY:
        if (s->accepted) {
            token = 1;
            goto done;
        }
        s->accepted = 1;
        token = 1;
        break;
    case MIME_BOOT_DRIVER_START: {
        if (!argument || s->accepted || s->highwater == UINT32_MAX)
            goto done;
        uint32_t id = ++s->highwater;
        for (unsigned i = 0; i < MIME_ARRAY_COUNT(next.current.active); i++) {
            if (!next.current.active[i].id) {
                next.current.active[i] = (BootAttempt){argument, id, 0};
                token = (uint64_t)s->generation << 32 | id;
                break;
            }
        }
        if (!token && next.current.untracked != UINT32_MAX)
            next.current.untracked++;
        break;
    }
    case MIME_BOOT_DRIVER_DONE:
    case MIME_BOOT_DRIVER_FAILED: {
        if ((argument >> 32) != s->generation || !(uint32_t)argument)
            goto done;
        unsigned i = 0;
        while (i < MIME_ARRAY_COUNT(next.current.active) && next.current.active[i].id != (uint32_t)argument)
            i++;
        if (i == MIME_ARRAY_COUNT(next.current.active))
            goto done;
        BootAttempt *attempt = &next.current.active[i];
        if (event == MIME_BOOT_DRIVER_FAILED) {
            s->last_failed = attempt->id;
            s->failed_name = attempt->identity;
        } else {
            s->last_done = attempt->id;
            s->completed_name = attempt->identity;
        }
        *attempt = (BootAttempt){};
        break;
    }
    case MIME_BOOT_CLEAN:
        s->terminal = BOOT_CLEAN;
        break;
    case MIME_BOOT_GUEST_HALT_ERROR:
        s->terminal = BOOT_GUEST_HALT_ERROR;
        next.current.shutdown_status = (uint32_t)argument;
        break;
    case MIME_BOOT_SHUTDOWN_FAILED:
        next.current.shutdown_status = (uint32_t)argument;
        token = 1;
        break;
    case MIME_BOOT_FORCE_SNAPSHOT:
        if (s->snapshot_result)
            goto done;
        s->force_requested = 1;
        s->snapshot_result = (uint32_t)argument;
        break;
    case MIME_BOOT_FAILED:
        s->terminal = BOOT_FAILED;
        break;
    case MIME_BOOT_HOST_STOP:
        s->terminal = BOOT_HOST_STOP;
        break;
    case MIME_BOOT_FORCE_REQUESTED:
        if (s->force_requested)
            goto done;
        s->force_requested = 1;
        break;
    default:
        goto done;
    }
    if (!publish(&next))
        token = 0;
    else if (event == MIME_BOOT_READY)
        mime_info("boot record: %u durable publications in %llu us", publications,
                  (unsigned long long)(publication_ns / 1000));
done:
    pthread_mutex_unlock(&lock);
    return token;
}
