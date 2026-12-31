/* host filesystem device. guest volumes map to host directories; mimefs forwards IRPs here. */
#include "vmm.h"
#include "boot_record.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#ifdef __APPLE__
#include <sys/mount.h>
#else
#include <linux/fiemap.h>
#include <linux/fs.h>
#include <linux/openat2.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#endif
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#define FILE_SUPERSEDED 0
#define FILE_OPENED 1
#define FILE_CREATED 2
#define FILE_OVERWRITTEN 3

#define FILE_ATTRIBUTE_READONLY 0x01
#define FILE_ATTRIBUTE_HIDDEN 0x02
#define FILE_ATTRIBUTE_SYSTEM 0x04
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_REPARSE_POINT 0x400
#define FILE_ATTRIBUTE_ARCHIVE 0x20
#define FILE_ATTRIBUTE_NORMAL 0x80
#define FILE_ATTRIBUTE_SPARSE_FILE 0x200u

static uint64_t errno_status(int err)
{
    switch (err) {
    case ENOENT: return MIME_HC_STATUS_NOT_FOUND;
    case EACCES:
    case EPERM:
    case EROFS: return MIME_HC_STATUS_ACCESS_DENIED;
    case EEXIST: return MIME_HC_STATUS_EXISTS;
    case ENOTDIR: return MIME_HC_STATUS_NOT_DIRECTORY;
    case EISDIR: return MIME_HC_STATUS_IS_DIRECTORY;
    case ENOMEM: return MIME_HC_STATUS_NO_MEMORY;
    case ENOTEMPTY: return MIME_HC_STATUS_NOT_EMPTY;
    default: return MIME_HC_STATUS_IO_ERROR;
    }
}

uint64_t mime_fs_status_of(int err)
{
    return errno_status(err);
}

/*
 * MIME_FS_FAULT=<end>,<skip>,<count>[;...] injects short writes into paths ending in <end>. after <skip>
 * writes, <count> writes return half the requested bytes without error, simulating a filesystem running out
 * of space mid-write.
 */
#define FAULT_MAX 4
static struct {
    char text[256];
    unsigned skip, count, seen;
} g_fault[FAULT_MAX];
static unsigned g_fault_count;
static pthread_once_t g_fault_once = PTHREAD_ONCE_INIT;
static _Thread_local int g_match_case_error;

static void fault_init(void)
{
    const char *spec = getenv("MIME_FS_FAULT");
    while (spec && *spec && g_fault_count < FAULT_MAX) {
        const char *c1 = strchr(spec, ',');
        const char *c2 = c1 ? strchr(c1 + 1, ',') : nullptr;
        if (!c2 || (size_t)(c1 - spec) >= sizeof(g_fault[0].text))
            return;
        char *end;
        __typeof__(g_fault[0]) *f = &g_fault[g_fault_count++];
        memcpy(f->text, spec, (size_t)(c1 - spec));
        f->skip = (unsigned)strtoul(c1 + 1, nullptr, 10);
        f->count = (unsigned)strtoul(c2 + 1, &end, 10);
        mime_warn("fs: writes to files with a path ending in '%s' come back short %u times after %u", f->text, f->count,
                  f->skip);
        spec = *end == ';' ? end + 1 : end;
    }
}

static bool fault_hits(const char *path)
{
    pthread_once(&g_fault_once, fault_init);
    if (!g_fault_count)
        return false;
    size_t have = strlen(path);
    for (unsigned i = 0; i < g_fault_count; i++) {
        size_t want = strlen(g_fault[i].text);
        if (have < want || strcmp(path + have - want, g_fault[i].text))
            continue;
        unsigned seen = __atomic_fetch_add(&g_fault[i].seen, 1, __ATOMIC_SEQ_CST);
        if (seen >= g_fault[i].skip && seen - g_fault[i].skip < g_fault[i].count)
            return true;
    }
    return false;
}

static uint64_t flush_fd(int fd)
{
    int result;
    do {
        result = fsync(fd);
    } while (result != 0 && errno == EINTR);
    return result == 0 ? MIME_HC_STATUS_OK : errno_status(errno);
}

static int open_parent(const char *path)
{
    char parent[MIME_PATH_MAX];
    mime_strlcpy(parent, path, sizeof(parent));
    char *slash = strrchr(parent, '/');
    if (!slash) {
        errno = EINVAL;
        return -1;
    }
    if (slash == parent)
        slash++;
    *slash = 0;
    return open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

static uint64_t flush_parent(const char *path)
{
    int fd = open_parent(path);
    if (fd < 0)
        return errno_status(errno);
    uint64_t status = flush_fd(fd);
    close(fd);
    return status;
}

/*
 * avoid access-time updates, which can wait for journal commits during reads and directory scans. one
 * database flush stalled Helium startup file calls for 4 to 16 ms. only the file owner can use this flag;
 * other callers fall back to plain open.
 */
static int open_quiet(const char *path, int flags, mode_t mode)
{
#ifdef O_NOATIME
    int fd = open(path, flags | O_NOATIME, mode);
    if (fd >= 0 || errno != EPERM)
        return fd;
#endif
    return open(path, flags, mode);
}

static DIR *opendir_quiet(const char *path)
{
    int fd = open_quiet(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    DIR *dir = fd < 0 ? nullptr : fdopendir(fd);
    if (fd >= 0 && !dir) {
        int error = errno;
        close(fd);
        errno = error;
    }
    return dir;
}

static struct timespec filetime_to_ts(uint64_t filetime)
{
    uint64_t ticks = filetime;
    /* a time before 1970 is the start of it. */
    if (ticks < 11644473600ull * 10000000ull)
        ticks = 11644473600ull * 10000000ull;
    ticks -= 11644473600ull * 10000000ull;
    return (struct timespec){.tv_sec = (time_t)(ticks / 10000000ull), .tv_nsec = (long)(ticks % 10000000ull) * 100};
}

/* names windows keeps both hidden and system, which no unix file mode says. */
static bool system_name(const char *path, const char *name)
{
    unsigned char c = (unsigned char)name[0];
    if (c >= 'A' && c <= 'Z')
        c = (unsigned char)(c + ('a' - 'A'));
    switch (c) {
    case '$':
        return !strcasecmp(name, "$Recycle.Bin");
    case 'a':
        return !strcasecmp(name, "Application Data") || !strcasecmp(name, "All Users");
    case 'c':
        if (!strcasecmp(name, "Cookies"))
            return true;
        if (!strcasecmp(name, "config")) {
            static const char config[] = "Windows/System32/config";
            size_t length = strlen(path), tail = sizeof(config) - 1;
            return length > tail && !strcasecmp(path + length - tail, config);
        }
        return false;
    case 'd':
        return !strcasecmp(name, "Documents and Settings") || !strcasecmp(name, "DumpStack.log.tmp") ||
               !strcasecmp(name, "Default User") || !strcasecmp(name, "Default");
    case 'h':
        return !strcasecmp(name, "hiberfil.sys");
    case 'l':
        return !strcasecmp(name, "Local Settings");
    case 'm':
        return !strcasecmp(name, "My Documents") || !strcasecmp(name, "My Music") ||
               !strcasecmp(name, "My Pictures") || !strcasecmp(name, "My Videos");
    case 'n':
        return !strcasecmp(name, "NetHood");
    case 'p':
        return !strcasecmp(name, "pagefile.sys") || !strcasecmp(name, "PrintHood");
    case 'r':
        return !strcasecmp(name, "Recent");
    case 's':
        return !strcasecmp(name, "System Volume Information") || !strcasecmp(name, "swapfile.sys") ||
               !strcasecmp(name, "SendTo") || !strcasecmp(name, "Start Menu");
    case 't':
        return !strcasecmp(name, "Templates");
    default:
        return false;
    }
}

static void fill_info(const MimeFsStat *s, const char *path, int fd, const char *name, MimeFsInfo *info)
{
    const struct stat *st = &s->st;
    memset(info, 0, sizeof(*info));
    bool dir = S_ISDIR(st->st_mode);
    MimeFsTimes times;
    mime_fs_times(path, fd, s, &times);
    info->size = dir ? 0 : (uint64_t)st->st_size;
    info->allocation_size = dir ? 0 : (uint64_t)st->st_blocks * 512;
    info->creation_time = times.creation;
    info->access_time = times.access;
    info->write_time = times.write;
    info->change_time = times.change;
    info->file_id = (uint64_t)st->st_ino;
    /* a directory is one name on ntfs, where the host counts the entries that point back to it. */
    info->links = dir ? 1 : (uint32_t)st->st_nlink;
    uint32_t attrs = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    if (S_ISLNK(st->st_mode)) {
        /* a link has no data of its own, and the permissions of a host link are not its own to give. */
        bool linked_dir = false;
        uint32_t tag = MIME_REPARSE_TAG_SYMLINK;
        mime_fs_link_kind(path, &tag, &linked_dir);
        info->size = info->allocation_size = 0;
        info->links = 1;
        info->reparse_tag = tag;
        attrs = FILE_ATTRIBUTE_REPARSE_POINT | (linked_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE);
    } else if (!(st->st_mode & S_IWUSR)) {
        attrs |= FILE_ATTRIBUTE_READONLY;
    }
    /* what the guest set stands, and with it a file is archived only when the guest said so. */
    if (times.has_attributes && !S_ISLNK(st->st_mode))
        attrs = (attrs & ~(uint32_t)FILE_ATTRIBUTE_ARCHIVE) | (times.attributes & (dir ? ~0u : ~(uint32_t)FILE_ATTRIBUTE_READONLY));
    if (name && name[0] == '.' && strcmp(name, ".") != 0 && strcmp(name, "..") != 0)
        attrs |= FILE_ATTRIBUTE_HIDDEN;
    if (name && system_name(path, name))
        attrs |= FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
    info->attributes = attrs;
}

/*
 * resolve missing path components case-insensitively below the volume root. the first component with no
 * matching directory entry stays as written for creation.
 */
static void match_case(char *path, size_t root_length)
{
    g_match_case_error = 0;
    struct stat st;
    if (lstat(path, &st) == 0)
        return;
    char *component = path + root_length;
    while (*component == '/')
        component++;
    while (*component) {
        char *end = strchr(component, '/');
        if (end)
            *end = 0;
        bool found = lstat(path, &st) == 0;
        if (!found) {
            char *dir_end = component - 1;
            *dir_end = 0;
            const char *dir_path = dir_end == path ? "/" : path;
            char spelling[256];
            bool known = false;
            found = strlen(component) < sizeof(spelling) && mime_dir_spelling(dir_path, component, spelling, &known);
            if (found) {
                memcpy(component, spelling, strlen(component));
            } else if (!known || strlen(component) >= sizeof(spelling)) {
                DIR *dir = opendir_quiet(dir_path);
                struct dirent *e;
                if (!dir) {
                    if (errno != ENOENT)
                        g_match_case_error = errno;
                } else {
                    errno = 0;
                    while ((e = readdir(dir))) {
                        if (strlen(e->d_name) == strlen(component) && mime_names_same(e->d_name, component)) {
                            memcpy(component, e->d_name, strlen(component));
                            found = true;
                            break;
                        }
                    }
                    if (!found && errno != 0 && errno != ENOENT)
                        g_match_case_error = errno;
                    int close_status = closedir(dir);
                    if (!found && close_status != 0 && errno != ENOENT)
                        g_match_case_error = errno;
                }
            }
            *dir_end = '/';
        }
        if (end)
            *end = '/';
        if (!found || !end)
            return;
        component = end + 1;
    }
}

void mime_fs_match_case(char *path, size_t root_length)
{
    match_case(path, root_length);
}

/* converts a guest volume path to a host path, refusing to escape the volume. */
static bool host_path(MimeVm *vm, uint32_t volume, const uint16_t *path, uint32_t chars, char *out, size_t out_size)
{
    char root[MIME_PATH_MAX];
    if (!mime_fs_volume_root(vm, volume, root, sizeof(root)))
        return false;

    char utf8[MIME_PATH_MAX * 2];
    mime_utf16_to_utf8(utf8, sizeof(utf8), path, chars);

    /* split into components, normalising separators, '.' and '..'. */
    char *components[256];
    int depth = 0;
    char *save = nullptr;
    for (char *p = utf8; *p; p++) {
        if (*p == '\\')
            *p = '/';
    }
    for (char *tok = strtok_r(utf8, "/", &save); tok; tok = strtok_r(nullptr, "/", &save)) {
        if (strcmp(tok, ".") == 0)
            continue;
        if (strcmp(tok, "..") == 0) {
            if (depth > 0)
                depth--;
            continue;
        }
        if (depth == 256)
            return false;
        components[depth++] = tok;
    }

    size_t n = (size_t)snprintf(out, out_size, "%s", root);
    for (int i = 0; i < depth; i++) {
        n += (size_t)snprintf(out + n, n < out_size ? out_size - n : 0, "/%s", components[i]);
        if (n >= out_size)
            return false;
    }
    if (n == 0)
        snprintf(out, out_size, "/");
    if (depth) {
        match_case(out, strlen(root));
        if (g_match_case_error)
            return false;
    }
    return true;
}

/* The descriptor table and negative cache are process-wide. Host calls
 * and handle-table operations stay outside this lock. */
static pthread_mutex_t g_sd_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_sd_generation = 1;

static void sd_changed(void)
{
    pthread_mutex_lock(&g_sd_lock);
    g_sd_generation++;
    pthread_mutex_unlock(&g_sd_lock);
}

static void sd_memory_forget(const struct stat *st);

/* Registry persistence and the Passport wrapping secret, including their staging files. */
static bool is_private_registry(MimeVm *vm, const char *path)
{
    size_t root = strlen(vm->paths->drive_c);
    if (strncmp(path, vm->paths->drive_c, root))
        return false;
    const char *name = path + root;
    return !strcasecmp(name, "/Windows/System32/config/registry.journal") ||
           !strcasecmp(name, "/Windows/System32/config/registry.journal.new") ||
           !strcasecmp(name, "/Windows/System32/config/passport.wrap") ||
           !strcasecmp(name, "/Windows/System32/config/passport.wrap.new");
}

/*
 * Linux file windows use a separate lock: mapping changes can wait a millisecond for all vCPUs, and must not
 * block other file calls. macOS fills windows on demand under the file lock.
 */
#ifdef __linux__
#define WINDOW_LOCK(vm) (&(vm)->window_lock)
#else
#define WINDOW_LOCK(vm) (&(vm)->fs_lock)
#endif

/*
 * A shared lock keeps published paths alive across host calls. Replacements and
 * delete-on-close take it exclusively, before fs_lock, through the namespace
 * change and handle updates. This covers the link and reparse helpers too.
 */
static pthread_rwlock_t g_namespace_lock = PTHREAD_RWLOCK_INITIALIZER;

/*
 * vm->fs_lock protects handle lookup and updates, windows and handle paths. release it for slow host
 * operations: a 13 ms flush must not block unrelated guest requests. each handle has one active guest request
 * and closes after its final request.
 */
static MimeFsHandle *get_handle(MimeVm *vm, uint64_t h)
{
    MimeFsHandle *fh = nullptr;
    pthread_mutex_lock(&vm->fs_lock);
    if (h && h <= vm->fs_handle_slots)
        fh = *mime_fs_handle_slot(vm, (uint32_t)(h - 1));
    pthread_mutex_unlock(&vm->fs_lock);
    return fh;
}

/* a free slot after the last one taken, or a new chunk of them. 0 when a million files are open. */
static uint64_t alloc_handle(MimeVm *vm, MimeFsHandle *fh)
{
    uint64_t h = 0;
    pthread_mutex_lock(&vm->fs_lock);
    for (uint32_t n = 0; n < vm->fs_handle_slots; n++) {
        uint32_t i = (vm->fs_handle_next + n) % vm->fs_handle_slots;
        MimeFsHandle **slot = mime_fs_handle_slot(vm, i);
        if (!*slot) {
            *slot = fh;
            h = i + 1;
            break;
        }
    }
    if (!h && vm->fs_handle_slots < MIME_VMM_FS_CHUNK * MIME_VMM_FS_CHUNKS) {
        MimeFsHandle **chunk = calloc(MIME_VMM_FS_CHUNK, sizeof(*chunk));
        if (chunk) {
            vm->fs_handles[vm->fs_handle_slots / MIME_VMM_FS_CHUNK] = chunk;
            chunk[0] = fh;
            h = vm->fs_handle_slots + 1;
            vm->fs_handle_slots += MIME_VMM_FS_CHUNK;
        }
    }
    if (h) {
        vm->fs_handle_next = (uint32_t)(h % vm->fs_handle_slots);
        pthread_mutex_init(&fh->append_lock, nullptr);
    }
    pthread_mutex_unlock(&vm->fs_lock);
    return h;
}

static void free_dir_entries(MimeFsHandle *fh);

/* The existing journal caller adopts a replacement only on rename success.
 * Remember an error from the directory writeback on that exact open file.
 * Its next flush still syncs the file and reports the outstanding error.
 * Only failing handles enter the list. Reopening syncs the directory anew. */
typedef struct JournalSyncError {
    struct JournalSyncError *next;
    MimeFsHandle *file;
    uint64_t status;
} JournalSyncError;

static pthread_mutex_t g_sync_lock = PTHREAD_MUTEX_INITIALIZER;
static JournalSyncError *g_sync_errors;

static uint64_t journal_sync_status(MimeFsHandle *fh, bool closing)
{
    if (!__atomic_load_n(&g_sync_errors, __ATOMIC_ACQUIRE))
        return MIME_HC_STATUS_OK;
    uint64_t status = MIME_HC_STATUS_OK;
    pthread_mutex_lock(&g_sync_lock);
    JournalSyncError *prev = nullptr;
    for (JournalSyncError *e = __atomic_load_n(&g_sync_errors, __ATOMIC_RELAXED); e; e = e->next) {
        if (e->file == fh) {
            status = e->status;
            if (closing) {
                if (prev)
                    prev->next = e->next;
                else
                    __atomic_store_n(&g_sync_errors, e->next, __ATOMIC_RELEASE);
                free(e);
            }
            break;
        }
        prev = e;
    }
    pthread_mutex_unlock(&g_sync_lock);
    return status;
}

static void remember_journal_error(JournalSyncError *error, MimeFsHandle *fh, uint64_t status)
{
    pthread_mutex_lock(&g_sync_lock);
    JournalSyncError *first = __atomic_load_n(&g_sync_errors, __ATOMIC_RELAXED);
    for (JournalSyncError *e = first; e; e = e->next) {
        if (e->file == fh) {
            pthread_mutex_unlock(&g_sync_lock);
            free(error);
            return;
        }
    }
    *error = (JournalSyncError){.next = first, .file = fh, .status = status};
    __atomic_store_n(&g_sync_errors, error, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_sync_lock);
}

/* The namespace writer lock is held and the descriptor still pins the inode.
 * Link handles refer to the link itself, so compare them with lstat as well. */
static void delete_on_close(MimeFsHandle *fh)
{
    MimeFsStat gone;
    if (fh->fd < 0 || !fh->host_path || mime_fs_fstat(fh->fd, &gone) != 0 || mime_boot_directory_protected(&gone.st))
        return;

    struct stat at_path;
    if (lstat(fh->host_path, &at_path) != 0 || at_path.st_dev != gone.st.st_dev || at_path.st_ino != gone.st.st_ino)
        return;
    MimeFsTimes times = {};
    mime_fs_times(fh->host_path, fh->is_link ? -1 : fh->fd, &gone, &times);
    mime_fswatch_self(fh->host_path, MIME_FSWATCH_REMOVE);
    if (fh->is_dir ? rmdir(fh->host_path) != 0 : unlink(fh->host_path) != 0) {
        mime_fswatch_self(fh->host_path, MIME_FSWATCH_UNDO_REMOVE);
        return;
    }
    pthread_mutex_lock(&g_sd_lock);
    g_sd_generation++;
    if (fh->is_dir || gone.st.st_nlink <= 1)
        sd_memory_forget(&gone.st);
    pthread_mutex_unlock(&g_sd_lock);
    mime_fs_tunnel_add(fh->host_path, times.creation);
    if (gone.st.st_nlink <= 1)
        mime_fs_times_forget(&gone.st);
}

static void free_handle(MimeVm *vm, uint64_t h, bool namespace_locked)
{
    MimeFsHandle *fh = nullptr;
    bool namespace_acquired = false;
    pthread_mutex_lock(&vm->fs_lock);
    if (h && h <= vm->fs_handle_slots) {
        MimeFsHandle **slot = mime_fs_handle_slot(vm, (uint32_t)(h - 1));
        fh = *slot;
        if (fh && fh->delete_on_close) {
            /* Leave the handle visible while waiting. A rename may update its
             * path or clear the disposition before we acquire the writer lock. */
            if (!namespace_locked) {
                pthread_mutex_unlock(&vm->fs_lock);
                pthread_rwlock_wrlock(&g_namespace_lock);
                namespace_acquired = true;
                pthread_mutex_lock(&vm->fs_lock);
            }
            if (*slot != fh)
                fh = nullptr;
        }
        if (fh)
            *slot = nullptr;
    }
    pthread_mutex_unlock(&vm->fs_lock);
    if (namespace_locked || namespace_acquired) {
        if (fh && fh->delete_on_close)
            delete_on_close(fh);
        if (namespace_acquired)
            pthread_rwlock_unlock(&g_namespace_lock);
    }
    if (!fh)
        return;
    journal_sync_status(fh, true);
    pthread_mutex_destroy(&fh->append_lock);
    if (fh->fd >= 0)
        close(fh->fd);
    if (fh->append_tried && fh->append_fd >= 0)
        close(fh->append_fd);
    free(fh->host_path);
    free_dir_entries(fh);
    free(fh);
}

/* windows refuses to mark a directory that still has entries for deletion. */
static bool dir_empty(const char *path)
{
    DIR *d = opendir(path);
    if (!d)
        return true;
    struct dirent *e;
    bool empty = true;
    while (empty && (e = readdir(d)))
        empty = !strcmp(e->d_name, ".") || !strcmp(e->d_name, "..");
    closedir(d);
    return empty;
}

/*
 * a write through a handle that keeps a time leaves it as it was. the host moved the write time, and with it the
 * change time, so those are put back, or the change time is made now where only the write time was kept.
 */
static void times_after_write(MimeFsHandle *fh, const MimeFsStat *before, const MimeFsTimes *kept)
{
    if (fh->frozen & MIME_FS_TIME_WRITE) {
        struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}, before->st.st_mtim};
        futimens(fh->fd, times);
    }
    if (fh->frozen & MIME_FS_TIME_CHANGE) {
        uint64_t change = kept->change;
        mime_fs_times_set(fh->host_path, fh->fd, nullptr, &change);
    } else if (fh->frozen & MIME_FS_TIME_WRITE) {
        mime_fs_times_changed(fh->host_path, fh->fd);
    }
}

/*
 * sets the times and the read only attribute of an open file the way NTFS does. a time that is set stops this
 * handle from updating it with its own writes, and so does a time given as -1 until it is given as -2. a change
 * to the file is a change time of now, unless the handle keeps that or the caller gave one.
 */
static uint64_t fs_set_basic(MimeVm *vm, MimeFsHandle *fh, uint64_t pa)
{
    const MimeFsBasic *basic = mime_vm_phys(vm, pa, sizeof(*basic));
    if (!basic || fh->fd < 0)
        return MIME_HC_STATUS_INVALID;
    MimeFsBasic b = *basic;
    if (fh->is_link) {
        /* a link keeps the times of the host's link and no attributes of its own. */
        struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_nsec = UTIME_OMIT}};
        if (b.mask & MIME_FS_BASIC_ACCESS)
            times[0] = filetime_to_ts(b.access_time);
        if (b.mask & MIME_FS_BASIC_WRITE)
            times[1] = filetime_to_ts(b.write_time);
        if ((b.mask & (MIME_FS_BASIC_ACCESS | MIME_FS_BASIC_WRITE)) &&
            utimensat(AT_FDCWD, fh->host_path, times, AT_SYMLINK_NOFOLLOW) != 0)
            return errno_status(errno);
        return MIME_HC_STATUS_OK;
    }
    bool change_kept = (fh->frozen & MIME_FS_TIME_CHANGE) || (b.freeze & MIME_FS_TIME_CHANGE);
    bool changed = false;
    if (b.mask & MIME_FS_BASIC_TOUCH) {
        if (!fh->no_access_update)
            mime_fs_touch_access(fh, false);
        b.mask &= ~(uint32_t)MIME_FS_BASIC_TOUCH;
        if (!b.mask && !b.freeze && !b.thaw)
            return MIME_HC_STATUS_OK;
    }
    if (b.mask & (MIME_FS_BASIC_ACCESS | MIME_FS_BASIC_WRITE)) {
        struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_nsec = UTIME_OMIT}};
        if (b.mask & MIME_FS_BASIC_ACCESS)
            times[0] = filetime_to_ts(b.access_time);
        if (b.mask & MIME_FS_BASIC_WRITE)
            times[1] = filetime_to_ts(b.write_time);
        if (futimens(fh->fd, times) != 0)
            return errno_status(errno);
        changed = true;
    }
    /* a directory without write permission cannot have files made in it, which is not what read only means for it. */
    if ((b.mask & MIME_FS_BASIC_READONLY) && !fh->is_dir) {
        struct stat st;
        if (fstat(fh->fd, &st) != 0)
            return errno_status(errno);
        mode_t mode = st.st_mode & 07777;
        if (b.attributes & FILE_ATTRIBUTE_READONLY)
            mode &= ~(mode_t)(S_IWUSR | S_IWGRP | S_IWOTH);
        else
            mode |= S_IWUSR;
        if (mode != (st.st_mode & 07777)) {
            if (fchmod(fh->fd, mode) != 0)
                return errno_status(errno);
            changed = true;
        }
    }
    /* the other attributes are kept beside the times, as the host has none of them. */
    if (b.mask & MIME_FS_BASIC_READONLY) {
        MimeFsStat before;
        MimeFsTimes kept;
        uint32_t wanted = b.attributes & MIME_FS_KEPT_ATTRIBUTES;
        if (!fh->is_dir)
            wanted &= ~(uint32_t)FILE_ATTRIBUTE_READONLY;
        bool known = mime_fs_fstat(fh->fd, &before) == 0;
        if (known)
            mime_fs_times(fh->host_path, fh->fd, &before, &kept);
        uint32_t current = known && kept.has_attributes ? kept.attributes : fh->is_dir ? 0 : FILE_ATTRIBUTE_ARCHIVE;
        wanted = (wanted & ~FILE_ATTRIBUTE_SPARSE_FILE) | (current & FILE_ATTRIBUTE_SPARSE_FILE);
        if (current != wanted) {
            changed = true;
            mime_fs_attributes_set(fh->host_path, fh->fd, wanted);
        }
    }
    uint64_t creation = b.creation_time, change = b.change_time, now = mime_fs_now();
    if (b.mask & MIME_FS_BASIC_CREATION)
        changed = true;
    if (!(b.mask & MIME_FS_BASIC_CHANGE) && changed && !change_kept)
        change = now;
    bool set_change = (b.mask & MIME_FS_BASIC_CHANGE) || (changed && !change_kept);
    if ((b.mask & MIME_FS_BASIC_CREATION) || set_change)
        mime_fs_times_set(fh->host_path, fh->fd, (b.mask & MIME_FS_BASIC_CREATION) ? &creation : nullptr,
                          set_change ? &change : nullptr);
    fh->frozen = (uint8_t)((fh->frozen | b.freeze) & ~b.thaw);
    return MIME_HC_STATUS_OK;
}

/* the zeroes a range of a file gets written as, in pieces of a fixed buffer. */
static uint64_t write_zeroes(int fd, uint64_t start, uint64_t end, uint64_t *count)
{
    static const uint8_t zeroes[65536];
    while (start < end) {
        size_t n = end - start < sizeof(zeroes) ? (size_t)(end - start) : sizeof(zeroes);
        ssize_t done = pwrite(fd, zeroes, n, (off_t)start);
        if (done < 0) {
            if (errno == EINTR)
                continue;
            return errno_status(errno);
        }
        if (!done)
            return MIME_HC_STATUS_IO_ERROR;
        start += (uint64_t)done;
        *count += (uint64_t)done;
    }
    return MIME_HC_STATUS_OK;
}

/*
 * FSCTL_SET_SPARSE, FSCTL_SET_ZERO_DATA and FSCTL_QUERY_ALLOCATED_RANGES on the host file. a file that is not sparse is
 * whole on windows, so the guest fills the holes the host left when the attribute changes; a sparse file frees the
 * pieces a zeroed range covers whole and writes zeroes in the rest, which is what allocates a piece there on ntfs.
 */
static uint64_t fs_sparse(MimeVm *vm, MimeFsHandle *fh, uint64_t op, uint64_t start, uint64_t end, uint64_t pa,
                          uint64_t capacity, uint64_t *count)
{
    MimeFsStat file;
    if (fh->is_dir || fh->is_link || mime_fs_fstat(fh->fd, &file) != 0 || !S_ISREG(file.st.st_mode))
        return MIME_HC_STATUS_INVALID;
    uint64_t size = (uint64_t)file.st.st_size;
    if (op == MIME_FS_SPARSE_MARK || op == MIME_FS_SPARSE_CLEAR) {
#if defined(__linux__)
        MimeFsTimes metadata;
        mime_fs_times(fh->host_path, fh->fd, &file, &metadata);
        uint32_t attributes = metadata.has_attributes ? metadata.attributes : FILE_ATTRIBUTE_ARCHIVE;
        bool mark = op == MIME_FS_SPARSE_MARK;
        if (!!(attributes & FILE_ATTRIBUTE_SPARSE_FILE) == mark)
            return MIME_HC_STATUS_OK;
        if (!mark && size && fallocate(fh->fd, FALLOC_FL_KEEP_SIZE, 0, (off_t)size) != 0)
            return errno_status(errno);
        uint32_t updated = mark ? attributes | FILE_ATTRIBUTE_SPARSE_FILE : attributes & ~FILE_ATTRIBUTE_SPARSE_FILE;
        mime_fs_attributes_set(fh->host_path, fh->fd, updated);
        mime_fs_times(fh->host_path, fh->fd, &file, &metadata);
        if (!!(metadata.attributes & FILE_ATTRIBUTE_SPARSE_FILE) != mark || !metadata.has_attributes)
            return MIME_HC_STATUS_IO_ERROR;
        if (!(fh->frozen & MIME_FS_TIME_CHANGE))
            mime_fs_times_changed(fh->host_path, fh->fd);
        return MIME_HC_STATUS_OK;
#else
        return MIME_HC_STATUS_UNSUPPORTED;
#endif
    }
    if (end > INT64_MAX || start > end)
        return MIME_HC_STATUS_INVALID;
    if (op == MIME_FS_RESERVE_ALLOCATION) {
#if defined(__linux__)
        if (!end || start || end < size)
            return MIME_HC_STATUS_INVALID;
        if (fallocate(fh->fd, FALLOC_FL_KEEP_SIZE, 0, (off_t)end) < 0)
            return errno == EOPNOTSUPP || errno == ENOSYS ? MIME_HC_STATUS_UNSUPPORTED : errno_status(errno);
        return MIME_HC_STATUS_OK;
#else
        return MIME_HC_STATUS_UNSUPPORTED;
#endif
    }
    if (op == MIME_FS_SPARSE_ZERO || op == MIME_FS_SPARSE_PUNCH) {
        *count = 0;
        if (end > size)
            end = size;
        if (start >= end)
            return MIME_HC_STATUS_OK;
        mime_fswatch_self(fh->host_path, MIME_FSWATCH_MODIFY);
        uint64_t status = MIME_HC_STATUS_OK;
#ifdef __linux__
        uint64_t first = (start + MIME_FS_SPARSE_UNIT - 1) & ~(MIME_FS_SPARSE_UNIT - 1);
        uint64_t last = end & ~(MIME_FS_SPARSE_UNIT - 1);
        if (op == MIME_FS_SPARSE_PUNCH && first < last) {
            status = write_zeroes(fh->fd, start, first, count);
            if (status == MIME_HC_STATUS_OK) {
                if (fallocate(fh->fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)first,
                              (off_t)(last - first)) == 0) {
                    *count += last - first;
                    start = last;
                } else if (errno == EOPNOTSUPP || errno == ENOSYS || errno == EINVAL) {
                    start = first;
                } else {
                    status = errno_status(errno);
                }
            }
        }
#endif
        if (status == MIME_HC_STATUS_OK)
            status = write_zeroes(fh->fd, start, end, count);
        mime_fswatch_self(fh->host_path, MIME_FSWATCH_MODIFY);
        return status;
    }
    if (op != MIME_FS_SPARSE_RANGES || capacity > MIME_FS_SPARSE_BATCH)
        return MIME_HC_STATUS_INVALID;
    MimeFsRange *out = capacity ? mime_vm_phys(vm, pa, capacity * sizeof(MimeFsRange)) : nullptr;
    if (capacity && !out)
        return MIME_HC_STATUS_INVALID;
    if (end > size)
        end = size;
    uint64_t n = 0, at = start;
#ifdef __linux__
    /* the extents the file has on the disk, preallocated ones too, which SEEK_DATA counts as holes. */
    enum { EXTENTS = MIME_FS_SPARSE_BATCH };
    alignas(struct fiemap) unsigned char storage[sizeof(struct fiemap) + EXTENTS * sizeof(struct fiemap_extent)];
    struct fiemap *map = (struct fiemap *)storage;
    bool mapped = false;
    while (at < end) {
        memset(storage, 0, sizeof(storage));
        map->fm_start = at;
        map->fm_length = end - at;
        map->fm_flags = FIEMAP_FLAG_SYNC;
        map->fm_extent_count = EXTENTS;
        if (ioctl(fh->fd, FS_IOC_FIEMAP, map) != 0) {
            if (mapped)
                return errno_status(errno);
            break;
        }
        mapped = true;
        if (!map->fm_mapped_extents)
            break;
        uint64_t stop = at;
        for (uint32_t i = 0; i < map->fm_mapped_extents; i++) {
            const struct fiemap_extent *e = &map->fm_extents[i];
            uint64_t a = e->fe_logical < at ? at : e->fe_logical, b = e->fe_logical + e->fe_length;
            if (b > end)
                b = end;
            if (a < b) {
                if (n && n <= capacity && out[n - 1].offset + out[n - 1].length == a)
                    out[n - 1].length += b - a;
                else {
                    if (n < capacity)
                        out[n] = (MimeFsRange){a, b - a};
                    n++;
                }
            }
            stop = e->fe_logical + e->fe_length;
            if (e->fe_flags & FIEMAP_EXTENT_LAST)
                stop = end;
        }
        if (stop <= at)
            break;
        at = stop;
    }
    if (mapped) {
        *count = n;
        return MIME_HC_STATUS_OK;
    }
    at = start;
#endif
    while (at < end) {
        off_t data = lseek(fh->fd, (off_t)at, SEEK_DATA);
        if (data < 0) {
            if (errno == ENXIO)
                break;
            /* a host file system that cannot tell holes: all of it is data. */
            if (n < capacity)
                out[n] = (MimeFsRange){at, end - at};
            n++;
            break;
        }
        if ((uint64_t)data >= end)
            break;
        off_t hole = lseek(fh->fd, data, SEEK_HOLE);
        uint64_t stop = hole < 0 || (uint64_t)hole > end ? end : (uint64_t)hole;
        if (stop <= (uint64_t)data)
            return MIME_HC_STATUS_IO_ERROR;
        if (n < capacity)
            out[n] = (MimeFsRange){(uint64_t)data, stop - (uint64_t)data};
        n++;
        at = stop;
    }
    *count = n;
    return MIME_HC_STATUS_OK;
}

static void open_fill_sd(MimeVm *vm, MimeFsOpen *req, const char *path);

/* an open by id gives the name back, as the guest keeps names. */
static uint64_t fs_open_path(MimeVm *vm, MimeFsOpen *req, const char *path);

/* a link on the way: the guest gets the tag, where the link ends in its path and the names the link holds. */
static uint64_t fs_reparse_reply(MimeVm *vm, MimeFsOpen *req, const char *path, size_t through, int component)
{
    char link[MIME_PATH_MAX];
    memcpy(link, path, through);
    link[through] = 0;
    MimeFsReparse r;
    if (!mime_fs_link_read(vm, link, &r))
        return MIME_HC_STATUS_IO_ERROR;
    uint32_t prefix = mime_fs_guest_prefix(req->path, req->path_chars, component);
    uint32_t chars = r.substitute_chars + r.print_chars;
    if (!prefix || chars > MIME_ARRAY_COUNT(req->path))
        return MIME_HC_STATUS_INVALID;
    req->reparse_tag = r.tag;
    req->reparse_flags = r.flags;
    req->reparse_prefix = prefix;
    req->reparse_substitute = r.substitute_chars;
    memcpy(req->path, r.names, chars * sizeof(uint16_t));
    req->path_chars = chars;
    return MIME_HC_STATUS_REPARSE;
}

/* a link opened as itself: no data, the times and name of the link. */
static uint64_t fs_open_link(MimeVm *vm, MimeFsOpen *req, const char *path, const MimeFsStat *ls)
{
    uint32_t tag;
    bool directory;
    if (!mime_fs_link_kind(path, &tag, &directory))
        return MIME_HC_STATUS_NOT_FOUND;
    if (req->disposition == MIME_FS_DISP_CREATE)
        return MIME_HC_STATUS_EXISTS;
    if ((req->flags & MIME_FS_OPEN_DIRECTORY) && !directory)
        return MIME_HC_STATUS_NOT_DIRECTORY;
    if ((req->flags & MIME_FS_OPEN_NON_DIRECTORY) && directory)
        return MIME_HC_STATUS_IS_DIRECTORY;
    const char *leaf = strrchr(path, '/');
    leaf = leaf ? leaf + 1 : path;
    if (req->flags & MIME_FS_OPEN_STAT_ONLY) {
        fill_info(ls, path, -1, leaf, &req->info_out);
        req->handle_out = 0;
        req->action_out = FILE_OPENED;
        open_fill_sd(vm, req, path);
        return MIME_HC_STATUS_OK;
    }
    int fd = mime_fs_open_link(path);
    if (fd < 0)
        return errno_status(errno);
    MimeFsHandle *fh = mime_xcalloc(1, sizeof(*fh));
    fh->fd = fd;
    fh->is_link = true;
    fh->volume = req->volume;
    fh->host_path = mime_xstrdup(path);
    uint64_t h = alloc_handle(vm, fh);
    if (!h) {
        close(fd);
        free(fh->host_path);
        free(fh);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    MimeFsStat ms;
    if (mime_fs_fstat(fd, &ms) != 0)
        ms = *ls;
    fill_info(&ms, path, fd, leaf, &req->info_out);
    req->handle_out = h;
    req->action_out = FILE_OPENED;
    open_fill_sd(vm, req, path);
    return MIME_HC_STATUS_OK;
}

#ifdef __linux__
static int system_root_fd(MimeVm *vm)
{
    int cur = __atomic_load_n(&vm->drive_c_fd_plus1, __ATOMIC_ACQUIRE);
    if (cur > 0)
        return cur - 1;
    if (cur < 0)
        return -1;
    int fd = open_quiet(vm->paths->drive_c, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    int next = fd >= 0 ? fd + 1 : -1;
    int expected = 0;
    if (!__atomic_compare_exchange_n(&vm->drive_c_fd_plus1, &expected, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (fd >= 0)
            close(fd);
        return expected > 0 ? expected - 1 : -1;
    }
    return fd;
}

/* A mod probes many absent paths. Walk up the scratch path until an exact
 * directory opens, then check its case-insensitive index for the first
 * missing component. An uncertain result goes through normal resolution. */
static bool missing_game_path(int root_fd, char *path, size_t root_length, MimeFsOpen *req)
{
    char *relative = path + root_length + 1;
    const char *apps = strstr(relative, "/steamapps/");
    if (!apps || (strncmp(apps, "/steamapps/common/Victoria 3/", sizeof("/steamapps/common/Victoria 3/") - 1) &&
                  strncmp(apps, "/steamapps/workshop/content/529340/", sizeof("/steamapps/workshop/content/529340/") - 1) &&
                  strncmp(apps, "/steamapps/common/Hearts of Iron IV/", sizeof("/steamapps/common/Hearts of Iron IV/") - 1) &&
                  strncmp(apps, "/steamapps/workshop/content/394360/", sizeof("/steamapps/workshop/content/394360/") - 1)))
        return false;
    struct open_how directory = {.flags = O_PATH | O_DIRECTORY | O_CLOEXEC,
                                 .resolve = RESOLVE_NO_SYMLINKS | RESOLVE_BENEATH};
    bool parent_missing = false;
    char *separator = strrchr(relative, '/');
    while (separator && separator > apps) {
        *separator = 0;
        int parent = (int)syscall(SYS_openat2, root_fd, relative, &directory, sizeof(directory));
        if (parent < 0) {
            if (errno != ENOENT)
                return false;
            parent_missing = true;
            separator = strrchr(relative, '/');
            continue;
        }
        close(parent);
        char spelling[256];
        bool known = false;
        if (strlen(separator + 1) >= sizeof(spelling) ||
            mime_dir_spelling(path, separator + 1, spelling, &known) || !known)
            return false;
        req->action_out = parent_missing ? 1 : 0;
        return true;
    }
    return false;
}

/*
 * Fast path for exact-case, symlink-free read-only opens and stat-only queries on C: using Linux openat2
 * (RESOLVE_NO_SYMLINKS | RESOLVE_BENEATH). Collapses 8~12 per-component lstat/stat/open syscalls into 2 syscalls,
 * falling back cleanly to the full case-folding + reparse-point path on any mismatch (-ENOENT/-ELOOP/etc.).
 */
static bool fs_open_fast_system(MimeVm *vm, MimeFsOpen *req, uint64_t *status_out)
{
    if (req->volume != MIME_FS_VOLUME_SYSTEM || (req->flags & MIME_FS_OPEN_BY_ID))
        return false;
    bool stat_only = (req->flags & MIME_FS_OPEN_STAT_ONLY) != 0;
    bool write = (req->flags & MIME_FS_OPEN_WRITE) != 0;
    if (stat_only) {
        if (req->disposition != MIME_FS_DISP_OPEN)
            return false;
    } else if (req->disposition != MIME_FS_DISP_OPEN && req->disposition != MIME_FS_DISP_OPEN_IF) {
        return false;
    }
    int root_fd = system_root_fd(vm);
    if (root_fd < 0)
        return false;

    char full[MIME_PATH_MAX];
    size_t root_len = strlen(vm->paths->drive_c);
    if (root_len + 2 >= sizeof(full))
        return false;
    memcpy(full, vm->paths->drive_c, root_len);
    /* The root fd is already resolved. Build the relative part in place;
       dot components and overlong paths use the normal path resolver. */
    size_t n = root_len, begin = 0;
    unsigned depth = 0;
    char utf8[MIME_PATH_MAX * 2];
    size_t bytes = mime_utf16_to_utf8(utf8, sizeof(utf8), req->path, req->path_chars);
    for (size_t i = 0; i <= bytes; i++) {
        char c = utf8[i];
        if (c == '/' || c == '\\' || !c) {
            if (begin && full[begin] == '.' && (n == begin + 1 || (n == begin + 2 && full[begin + 1] == '.')))
                return false;
            if (!c)
                break;
            begin = 0;
            continue;
        }
        if (!begin) {
            if (++depth > 256 || n + 2 >= sizeof(full))
                return false;
            full[n++] = '/';
            begin = n;
        }
        if (n + 1 >= sizeof(full))
            return false;
        full[n++] = c;
    }
    if (!depth)
        return false;
    full[n] = 0;
    if (!stat_only && is_private_registry(vm, full))
        return false;

    const char *rel = full + root_len + 1;
    bool want_dir = (req->flags & MIME_FS_OPEN_DIRECTORY) != 0;
    bool want_file = (req->flags & MIME_FS_OPEN_NON_DIRECTORY) != 0;
    if (!stat_only && write && want_dir)
        return false;
    struct open_how how = {
        .flags = stat_only ? (uint64_t)(O_PATH | O_CLOEXEC | O_NOFOLLOW)
                           : (uint64_t)((write ? O_RDWR : O_RDONLY) | O_CLOEXEC | (want_dir ? O_DIRECTORY : 0)),
        .resolve = RESOLVE_NO_SYMLINKS | RESOLVE_BENEATH,
    };
#ifdef O_NOATIME
    if (!stat_only && !write)
        how.flags |= O_NOATIME;
#endif
    int fd = (int)syscall(SYS_openat2, root_fd, rel, &how, sizeof(how));
#ifdef O_NOATIME
    if (fd < 0 && !stat_only && !write && errno == EPERM) {
        how.flags &= ~(uint64_t)O_NOATIME;
        fd = (int)syscall(SYS_openat2, root_fd, rel, &how, sizeof(how));
    }
#endif
    if (fd < 0 && errno == ENOENT && req->disposition == MIME_FS_DISP_OPEN &&
        missing_game_path(root_fd, full, root_len, req)) {
        *status_out = MIME_HC_STATUS_NOT_FOUND;
        return true;
    }
    if (fd < 0)
        return false;

    MimeFsStat ms;
    if (mime_fs_fstat(fd, &ms) != 0 || S_ISLNK(ms.st.st_mode)) {
        close(fd);
        return false;
    }
    bool is_dir = S_ISDIR(ms.st.st_mode);
    const char *leaf = strrchr(full, '/') + 1;
    if (stat_only) {
        close(fd);
        if (want_dir && !is_dir) {
            *status_out = MIME_HC_STATUS_NOT_DIRECTORY;
            return true;
        }
        if (want_file && is_dir) {
            *status_out = MIME_HC_STATUS_IS_DIRECTORY;
            return true;
        }
        fill_info(&ms, full, -1, leaf, &req->info_out);
        req->handle_out = 0;
        req->action_out = FILE_OPENED;
        open_fill_sd(vm, req, full);
        *status_out = MIME_HC_STATUS_OK;
        return true;
    }
    if (want_dir && !is_dir) {
        close(fd);
        *status_out = MIME_HC_STATUS_NOT_DIRECTORY;
        return true;
    }
    if (want_file && is_dir) {
        close(fd);
        *status_out = MIME_HC_STATUS_IS_DIRECTORY;
        return true;
    }
    MimeFsHandle *fh = mime_xcalloc(1, sizeof(*fh));
    fh->fd = fd;
    fh->is_dir = is_dir;
    fh->volume = req->volume;
    fh->no_access_update = (req->flags & MIME_FS_OPEN_NO_ACCESS_TIME) != 0;
    fh->host_path = mime_xstrdup(full);
    uint64_t h = alloc_handle(vm, fh);
    if (!h) {
        close(fd);
        free(fh->host_path);
        free(fh);
        *status_out = MIME_HC_STATUS_NO_MEMORY;
        return true;
    }
    fill_info(&ms, full, fd, leaf, &req->info_out);
    req->handle_out = h;
    req->action_out = FILE_OPENED;
    open_fill_sd(vm, req, full);
    *status_out = MIME_HC_STATUS_OK;
    return true;
}
#endif

static uint64_t fs_open(MimeVm *vm, MimeFsOpen *req)
{
    char path[MIME_PATH_MAX];
    if (req->path_chars > MIME_ARRAY_COUNT(req->path))
        return MIME_HC_STATUS_INVALID;
#ifdef __linux__
    uint64_t fast_status;
    if (fs_open_fast_system(vm, req, &fast_status))
        return fast_status;
#endif
    if (req->flags & MIME_FS_OPEN_BY_ID) {
        if (!mime_fs_path_of_id(vm, req->volume, req->path, req->path_chars, path, sizeof(path))) {
            req->action_out = 0;
            return MIME_HC_STATUS_NOT_FOUND;
        }
        uint16_t name[MIME_ARRAY_COUNT(req->path)];
        uint32_t chars = mime_fs_guest_name(vm, req->volume, path, name, MIME_ARRAY_COUNT(name));
        if (!chars || chars >= MIME_ARRAY_COUNT(name))
            return MIME_HC_STATUS_INVALID;
        uint64_t status = fs_open_path(vm, req, path);
        if (status == MIME_HC_STATUS_OK) {
            memcpy(req->path, name, chars * sizeof(uint16_t));
            req->path_chars = chars;
        }
        return status;
    }
    if (!host_path(vm, req->volume, req->path, req->path_chars, path, sizeof(path)))
        return MIME_HC_STATUS_INVALID;
    /* a link in the path is for the guest to follow, which it does by opening the name its target gives. */
    size_t through;
    char root[MIME_PATH_MAX];
    if (!mime_fs_volume_root(vm, req->volume, root, sizeof(root)))
        return MIME_HC_STATUS_INVALID;
    int component = mime_fs_find_link(path, strlen(root), (req->flags & MIME_FS_OPEN_REPARSE_POINT) != 0, &through);
    if (component)
        return fs_reparse_reply(vm, req, path, through, component);
    return fs_open_path(vm, req, path);
}

static uint64_t fs_open_path(MimeVm *vm, MimeFsOpen *req, const char *path)
{
    MimeFsStat ms;
    if (req->flags & MIME_FS_OPEN_REPARSE_POINT) {
        MimeFsStat ls;
        if (mime_fs_lstat(path, &ls) == 0) {
            if (S_ISLNK(ls.st.st_mode)) {
                /* A relocated drive's host symlink is outside the guest namespace. Even a
                 * no-follow identity probe of the volume root must see the mounted directory. */
                char root[MIME_PATH_MAX];
                if (!mime_fs_volume_root(vm, req->volume, root, sizeof(root)))
                    return MIME_HC_STATUS_INVALID;
                if (strcmp(path, root))
                    return fs_open_link(vm, req, path, &ls);
            }
        } else if (errno != ENOENT && errno != ENOTDIR) {
            return errno_status(errno);
        }
    }
    bool exists = mime_fs_stat(path, &ms) == 0;
    if (!exists && errno != ENOENT && errno != ENOTDIR)
        return errno_status(errno);
    struct stat st = exists ? ms.st : (struct stat){0};
    if (req->flags & MIME_FS_OPEN_STAT_ONLY) {
        /* queries attributes without opening a handle. */
        if (!exists) {
            char parent[MIME_PATH_MAX];
            mime_strlcpy(parent, path, sizeof(parent));
            char *slash = strrchr(parent, '/');
            if (slash && slash != parent)
                *slash = 0;
            req->action_out = mime_dir_exists(parent) ? 0 : 1;
            return MIME_HC_STATUS_NOT_FOUND;
        }
        bool is_dir = S_ISDIR(st.st_mode);
        if ((req->flags & MIME_FS_OPEN_DIRECTORY) && !is_dir)
            return MIME_HC_STATUS_NOT_DIRECTORY;
        if ((req->flags & MIME_FS_OPEN_NON_DIRECTORY) && is_dir)
            return MIME_HC_STATUS_IS_DIRECTORY;
        const char *leaf = strrchr(path, '/');
        fill_info(&ms, path, -1, leaf ? leaf + 1 : path, &req->info_out);
        req->handle_out = 0;
        req->action_out = FILE_OPENED;
        open_fill_sd(vm, req, path);
        return MIME_HC_STATUS_OK;
    }
    bool want_dir = req->flags & MIME_FS_OPEN_DIRECTORY;
    bool want_file = req->flags & MIME_FS_OPEN_NON_DIRECTORY;
    bool write = req->flags & MIME_FS_OPEN_WRITE;
    bool private_registry = req->volume == MIME_FS_VOLUME_SYSTEM && is_private_registry(vm, path);
    int private_flags = private_registry ? O_NOFOLLOW : 0;
    uint32_t action = FILE_OPENED;
    int fd;

    if (exists) {
        bool is_dir = S_ISDIR(st.st_mode);
        if (req->disposition == MIME_FS_DISP_CREATE)
            return MIME_HC_STATUS_EXISTS;
        if (want_dir && !is_dir)
            return MIME_HC_STATUS_NOT_DIRECTORY;
        if (want_file && is_dir)
            return MIME_HC_STATUS_IS_DIRECTORY;
        if (is_dir) {
            fd = open_quiet(path, O_RDONLY | O_DIRECTORY, 0);
        } else {
            int flags = write ? O_RDWR : O_RDONLY;
            if (req->disposition == MIME_FS_DISP_OVERWRITE || req->disposition == MIME_FS_DISP_OVERWRITE_IF ||
                req->disposition == MIME_FS_DISP_SUPERSEDE) {
                flags = O_RDWR | O_TRUNC;
                action = req->disposition == MIME_FS_DISP_SUPERSEDE ? FILE_SUPERSEDED : FILE_OVERWRITTEN;
            }
            if (flags & O_TRUNC)
                mime_fswatch_self(path, MIME_FSWATCH_MODIFY);
            fd = open_quiet(path, flags | private_flags, 0);
            if (fd < 0 && errno == EACCES && !write)
                fd = open_quiet(path, O_RDONLY | private_flags, 0);
        }
    } else {
        if (req->disposition == MIME_FS_DISP_OPEN || req->disposition == MIME_FS_DISP_OVERWRITE) {
            char parent[MIME_PATH_MAX];
            mime_strlcpy(parent, path, sizeof(parent));
            char *slash = strrchr(parent, '/');
            if (slash && slash != parent)
                *slash = 0;
            req->action_out = mime_dir_exists(parent) ? 0 : 1; /* 1 means a parent directory is missing. */
            return MIME_HC_STATUS_NOT_FOUND;
        }
        /* record the guest-owned change before its notification can arrive. */
        mime_fswatch_self(path, MIME_FSWATCH_CREATE);
        if (want_dir) {
            if (mkdir(path, 0755) != 0) {
                int error = errno;
                mime_fswatch_self(path, MIME_FSWATCH_UNDO_CREATE);
                /* a parent that is not there makes the path missing, not the name. */
                req->action_out = error == ENOENT ? 1 : 0;
                return errno_status(error);
            }
            fd = open_quiet(path, O_RDONLY | O_DIRECTORY, 0);
        } else {
            fd = open(path, O_RDWR | O_CREAT | O_EXCL | private_flags, private_registry ? 0600 : 0644);
            if (fd < 0) {
                int error = errno;
                mime_fswatch_self(path, MIME_FSWATCH_UNDO_CREATE);
                /* another opener made the file between the look and the create, so the one that is there is opened. */
                if (error == EEXIST && req->disposition != MIME_FS_DISP_CREATE)
                    return fs_open_path(vm, req, path);
                req->action_out = error == ENOENT ? 1 : 0;
                errno = error;
            }
        }
        action = FILE_CREATED;
    }
    if (fd < 0)
        return errno_status(errno);
    if (mime_fs_fstat(fd, &ms) != 0 || (private_registry && S_ISREG(ms.st.st_mode) && fchmod(fd, 0600) != 0)) {
        uint64_t status = errno_status(errno);
        close(fd);
        return status;
    }
    if (private_registry && (!S_ISREG(ms.st.st_mode) || ms.st.st_nlink != 1)) {
        close(fd);
        return MIME_HC_STATUS_ACCESS_DENIED;
    }
    st = ms.st;
    if (action == FILE_CREATED) {
        /* a name that lost a file lately gives its creation time to the new one. */
        uint64_t tunneled;
        if (mime_fs_tunnel_take(path, &tunneled))
            mime_fs_times_set(path, fd, &tunneled, nullptr);
        else
            mime_fs_times_created(path, fd, &ms);
    } else if (action != FILE_OPENED && !S_ISDIR(st.st_mode)) {
        /* the file was emptied: that is a write, and a read as far as the access time goes. */
        struct timespec times[2] = {{.tv_nsec = UTIME_NOW}, {.tv_nsec = UTIME_OMIT}};
        clock_gettime(CLOCK_REALTIME, &times[0]);
        futimens(fd, times);
        mime_fs_fstat(fd, &ms);
    }
    if (private_registry) {
        /* A nonempty journal can also be a replacement whose parent sync failed. */
        uint64_t status = flush_parent(path);
        if (status != MIME_HC_STATUS_OK) {
            close(fd);
            return status;
        }
    }

    MimeFsHandle *fh = mime_xcalloc(1, sizeof(*fh));
    fh->fd = fd;
    fh->is_dir = S_ISDIR(st.st_mode);
    fh->volume = req->volume;
    fh->no_access_update = (req->flags & MIME_FS_OPEN_NO_ACCESS_TIME) != 0;
    fh->host_path = mime_xstrdup(path);
    uint64_t h = alloc_handle(vm, fh);
    if (!h) {
        close(fd);
        free(fh->host_path);
        free(fh);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    const char *leaf = strrchr(path, '/');
    fill_info(&ms, path, fd, leaf ? leaf + 1 : path, &req->info_out);
    req->handle_out = h;
    req->action_out = action;
    open_fill_sd(vm, req, path);
    return MIME_HC_STATUS_OK;
}

typedef struct CompactDirEntry {
    MimeFsInfo info;
    uint32_t name_chars;
    uint32_t name_off;
} CompactDirEntry;

typedef struct CompactDirList {
    CompactDirEntry *entries;
    uint16_t *names;
} CompactDirList;

static void free_dir_entries(MimeFsHandle *fh)
{
    CompactDirList *list = fh->dir_entries;
    if (!list)
        return;
    free(list->entries);
    free(list->names);
    free(list);
    fh->dir_entries = nullptr;
}

/* A negative result must also be a negative in mimefs. Anything requiring
 * Unicode folding or DOS wildcard rules is left to the guest. */
static bool dir_candidate(const uint16_t *pattern, uint32_t length, const char *name)
{
    uint32_t p = 0, n = 0, star = 0, retry = 0;
    while (name[n]) {
        unsigned char c = (unsigned char)name[n];
        if (c >= 128)
            return true;
        if (p < length && pattern[p] == '*') {
            star = ++p;
            retry = n;
        } else if (p < length && (pattern[p] == '?' || pattern[p] == c ||
                   ((c | 32) >= 'a' && (c | 32) <= 'z' && (pattern[p] | 32) == (c | 32)))) {
            p++;
            n++;
        } else if (star) {
            p = star;
            n = ++retry;
        } else {
            return false;
        }
    }
    while (p < length && (pattern[p] == '*' || (pattern[p] == '.' && p + 1 < length && pattern[p + 1] == '*')))
        p++;
    return p == length;
}

static int compact_dirent_cmp(const CompactDirEntry *x, const CompactDirEntry *y, const uint16_t *names)
{
    const uint16_t *nx = names + x->name_off;
    const uint16_t *ny = names + y->name_off;
    uint32_t n = MIME_MIN(x->name_chars, y->name_chars);
    for (uint32_t i = 0; i < n; i++) {
        uint16_t cx = nx[i], cy = ny[i];
        if (cx >= 'a' && cx <= 'z')
            cx -= 32;
        if (cy >= 'a' && cy <= 'z')
            cy -= 32;
        if (cx != cy)
            return cx < cy ? -1 : 1;
    }
    return (int)x->name_chars - (int)y->name_chars;
}

static void sort_compact_dirents(CompactDirEntry *a, uint32_t n, const uint16_t *names)
{
    if (n <= 1)
        return;
    /* in-place heapsort: O(n log n) worst-case, zero globals, moves 80B entries instead of 592B. */
    for (uint32_t start = n / 2; start-- > 0;) {
        uint32_t root = start;
        CompactDirEntry val = a[root];
        for (;;) {
            uint32_t child = root * 2 + 1;
            if (child >= n)
                break;
            if (child + 1 < n && compact_dirent_cmp(&a[child], &a[child + 1], names) < 0)
                child++;
            if (compact_dirent_cmp(&val, &a[child], names) >= 0)
                break;
            a[root] = a[child];
            root = child;
        }
        a[root] = val;
    }
    for (uint32_t end = n; --end > 0;) {
        CompactDirEntry val = a[end];
        a[end] = a[0];
        uint32_t root = 0;
        for (;;) {
            uint32_t child = root * 2 + 1;
            if (child >= end)
                break;
            if (child + 1 < end && compact_dirent_cmp(&a[child], &a[child + 1], names) < 0)
                child++;
            if (compact_dirent_cmp(&val, &a[child], names) >= 0)
                break;
            a[root] = a[child];
            root = child;
        }
        a[root] = val;
    }
}

static uint64_t load_dir(MimeVm *vm, MimeFsHandle *fh, const uint16_t *pattern, uint32_t length)
{
    for (uint32_t i = 0; i < length; i++) {
        uint16_t c = pattern[i];
        if (c >= 128 || c == '<' || c == '>' || c == '"') {
            length = 0;
            break;
        }
    }
    char path[MIME_PATH_MAX];
    pthread_mutex_lock(&vm->fs_lock);
    mime_strlcpy(path, fh->host_path, sizeof(path));
    pthread_mutex_unlock(&vm->fs_lock);
    DIR *dir = opendir_quiet(path);
    if (!dir)
        return errno_status(errno);
    int dfd = dirfd(dir);
    uint32_t capacity = 64, names_cap = 2048, names_used = 0, count = 0;
    CompactDirEntry *entries = malloc(capacity * sizeof(*entries));
    uint16_t *names = malloc(names_cap * sizeof(*names));
    uint64_t status = MIME_HC_STATUS_NO_MEMORY;
    if (!entries || !names)
        goto failed;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(dir);
        if (!e) {
            if (errno == EINTR)
                continue;
            if (errno) {
                status = errno_status(errno);
                goto failed;
            }
            break;
        }
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        if (length && !dir_candidate(pattern, length, e->d_name))
            continue;
        MimeFsStat st;
        char full[MIME_PATH_MAX];
        mime_path_join(full, sizeof(full), path, e->d_name);
        if ((dfd >= 0 ? mime_fs_lstat_at(dfd, e->d_name, &st) : mime_fs_lstat(full, &st)) != 0) {
            if (errno == ENOENT) /* Removed while enumerating. */
                continue;
            status = errno_status(errno);
            goto failed;
        }
        if (count == capacity) {
            if (capacity > UINT32_MAX / 2)
                goto failed;
            capacity *= 2;
            CompactDirEntry *more = realloc(entries, capacity * sizeof(*entries));
            if (!more)
                goto failed;
            entries = more;
        }
        uint16_t tmp_name[256];
        uint32_t nchars = (uint32_t)mime_utf8_to_utf16(tmp_name, MIME_ARRAY_COUNT(tmp_name), e->d_name);
        if (nchars > names_cap - names_used) {
            if (names_cap > UINT32_MAX / 2)
                goto failed;
            names_cap *= 2;
            uint16_t *more = realloc(names, names_cap * sizeof(*names));
            if (!more)
                goto failed;
            names = more;
        }
        CompactDirEntry *de = &entries[count++];
        memset(&de->info, 0, sizeof(de->info));
        fill_info(&st, full, -1, e->d_name, &de->info);
        de->name_chars = nchars;
        de->name_off = names_used;
        if (nchars) {
            memcpy(names + names_used, tmp_name, nchars * sizeof(uint16_t));
            names_used += nchars;
        }
    }
    if (closedir(dir) != 0) {
        status = errno_status(errno);
        goto discard;
    }
    CompactDirList *list = malloc(sizeof(*list));
    if (!list)
        goto discard;
    if (count > 1)
        sort_compact_dirents(entries, count, names);
    list->entries = entries;
    list->names = names;
    fh->dir_entries = list;
    fh->dir_count = count;
    return MIME_HC_STATUS_OK;

failed:
    closedir(dir); /* Preserve the earlier allocation or enumeration error. */
discard:
    free(entries);
    free(names);
    return status;
}


/*
 * store guest security descriptors in file extended attributes so they survive renames and restarts.
 * filesystems without attributes and host-owned files use a session-only table keyed by device and inode.
 */
#ifdef __APPLE__
#define SD_ATTRIBUTE "mime.security"
#define sd_get_attribute(path, buf, size) getxattr((path), SD_ATTRIBUTE, (buf), (size), 0, 0)
#define sd_set_attribute(path, buf, size) setxattr((path), SD_ATTRIBUTE, (buf), (size), 0, 0)
#define sd_remove_attribute(path) removexattr((path), SD_ATTRIBUTE, 0)
#else
#define SD_ATTRIBUTE "user.mime.security"
#define sd_get_attribute(path, buf, size) lgetxattr((path), SD_ATTRIBUTE, (buf), (size))
#define sd_set_attribute(path, buf, size) lsetxattr((path), SD_ATTRIBUTE, (buf), (size), 0)
#define sd_remove_attribute(path) lremovexattr((path), SD_ATTRIBUTE)
#endif

#define SD_MAX_BYTES (64u << 10)

typedef struct SdMemory {
    dev_t dev;
    ino_t ino;
    uint32_t length;
    uint8_t *data;
} SdMemory;

static SdMemory *g_sd_memory;
static size_t g_sd_memory_count;

static SdMemory *sd_memory_find(const struct stat *st)
{
    for (size_t i = 0; i < g_sd_memory_count; i++)
        if (g_sd_memory[i].dev == st->st_dev && g_sd_memory[i].ino == st->st_ino)
            return &g_sd_memory[i];
    return NULL;
}

static void sd_memory_forget(const struct stat *st)
{
    SdMemory *m = sd_memory_find(st);
    if (!m)
        return;
    free(m->data);
    *m = g_sd_memory[--g_sd_memory_count];
}

static void sd_memory_set(const struct stat *st, const void *data, uint32_t length)
{
    SdMemory *m = sd_memory_find(st);
    if (!length) {
        sd_memory_forget(st);
        return;
    }
    if (!m) {
        g_sd_memory = mime_xrealloc(g_sd_memory, (g_sd_memory_count + 1) * sizeof(*g_sd_memory));
        m = &g_sd_memory[g_sd_memory_count++];
        m->dev = st->st_dev;
        m->ino = st->st_ino;
        m->data = NULL;
    }
    m->data = mime_xrealloc(m->data, length);
    memcpy(m->data, data, length);
    m->length = length;
}

/* returns the stored descriptor length, 0 if absent, and bytes if they fit. runs syscalls without fs_lock. */
static ssize_t sd_read_path_unlocked(const char *path, bool memory_only, void *buf, size_t capacity)
{
    if (!memory_only) {
        ssize_t n = sd_get_attribute(path, buf, capacity);
        if (n >= 0)
            return n;
        if (errno == ERANGE) {
            n = sd_get_attribute(path, NULL, 0);
            if (n >= 0)
                return n;
        }
    }
    /* only descriptors that could not be persisted need table entries. */
    pthread_mutex_lock(&g_sd_lock);
    bool any = g_sd_memory_count != 0;
    pthread_mutex_unlock(&g_sd_lock);
    if (!any)
        return 0;
    struct stat st;
    if (lstat(path, &st) != 0)
        return 0;
    pthread_mutex_lock(&g_sd_lock);
    SdMemory *m = sd_memory_find(&st);
    ssize_t len = 0;
    if (m) {
        len = (ssize_t)m->length;
        if (m->length <= capacity)
            memcpy(buf, m->data, m->length);
    }
    pthread_mutex_unlock(&g_sd_lock);
    return len;
}

/*
 * cache paths without descriptors, since most opens check parent directories that have none. guest descriptor
 * changes and renames invalidate the cache. host-side descriptor changes remain unseen until that
 * invalidation.
 */
#define SD_NEGATIVE_SLOTS 4096
static struct {
    uint64_t hash;
    uint32_t generation;
} g_sd_negative[SD_NEGATIVE_SLOTS];

static uint64_t path_hash(const char *path, size_t length)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < length; i++)
        h = (h ^ (uint8_t)path[i]) * 1099511628211ull;
    return h | 1;
}

static bool sd_known_empty(const char *path, size_t length)
{
    uint64_t h = path_hash(path, length);
    return g_sd_negative[h % SD_NEGATIVE_SLOTS].hash == h && g_sd_negative[h % SD_NEGATIVE_SLOTS].generation == g_sd_generation;
}

static void sd_note_empty(const char *path, size_t length)
{
    uint64_t h = path_hash(path, length);
    g_sd_negative[h % SD_NEGATIVE_SLOTS].hash = h;
    g_sd_negative[h % SD_NEGATIVE_SLOTS].generation = g_sd_generation;
}

/*
 * finds the closest descriptor from the file up to the volume root. the result packs ancestor distance in the
 * high half and descriptor length in the low half; length 0 means absent.
 * runs without vm->fs_lock held so lgetxattr/lstat syscalls do not serialize other threads' opens.
 */
static uint64_t sd_nearest(MimeVm *vm, uint32_t volume, const char *host_path, void *buf, uint64_t capacity, uint64_t up,
                           uint64_t *result)
{
    bool system = volume == MIME_FS_VOLUME_SYSTEM;
    char path[MIME_PATH_MAX];
    mime_strlcpy(path, host_path, sizeof(path));
    size_t root = system ? strlen(vm->paths->drive_c) : 0;
    uint64_t distance = 0;
    for (uint64_t i = 0; i < up; i++) {
        char *slash = strrchr(path, '/');
        if (!slash || (size_t)(slash - path) < root || !system)
            return MIME_HC_STATUS_NOT_FOUND;
        *slash = 0;
        if (!path[0])
            return MIME_HC_STATUS_NOT_FOUND;
    }
    uint8_t scratch[16];
    for (;;) {
        size_t length = strlen(path);
        /* cache absent file and directory descriptors until a descriptor or name changes. */
        bool above = system;
        bool known_empty = false;
        uint32_t gen = 0;
        if (above) {
            pthread_mutex_lock(&g_sd_lock);
            gen = g_sd_generation;
            known_empty = sd_known_empty(path, length);
            pthread_mutex_unlock(&g_sd_lock);
        }
        ssize_t n = 0;
        if (!known_empty) {
            n = sd_read_path_unlocked(path, !system, buf ? buf : scratch, buf ? capacity : 0);
            if (n > 0) {
                *result = (distance << 32) | (uint64_t)n;
                return (uint64_t)n > capacity ? MIME_HC_STATUS_NO_MEMORY : MIME_HC_STATUS_OK;
            }
            if (above && n == 0) {
                pthread_mutex_lock(&g_sd_lock);
                bool stale = g_sd_generation != gen;
                if (!stale)
                    sd_note_empty(path, length);
                pthread_mutex_unlock(&g_sd_lock);
                if (stale)
                    continue;
            }
        }
        if (!system || length <= root)
            break;
        char *slash = strrchr(path, '/');
        if (!slash || (size_t)(slash - path) < root)
            break;
        *slash = 0;
        distance++;
    }
    *result = 0;
    return MIME_HC_STATUS_OK;
}

/* returns the nearest descriptor with open results to avoid a second guest exit. */
static void open_fill_sd(MimeVm *vm, MimeFsOpen *req, const char *path)
{
    req->sd_length = 0;
    req->sd_distance = 0;
    req->sd_status = MIME_HC_STATUS_OK;
    if (!(req->flags & MIME_FS_OPEN_WANT_SD))
        return;
    uint64_t result = 0;
    uint64_t status = sd_nearest(vm, req->volume, path, req->sd_data, sizeof(req->sd_data), 0, &result);
    req->sd_status = (uint32_t)status;
    req->sd_length = (uint32_t)result;
    req->sd_distance = (uint32_t)(result >> 32);
}

static uint64_t fs_get_sd(MimeVm *vm, MimeFsHandle *fh, uint64_t pa, uint64_t capacity, uint64_t up, uint64_t *result)
{
    void *buf = capacity ? mime_vm_phys(vm, pa, capacity) : NULL;
    if (capacity && !buf)
        return MIME_HC_STATUS_INVALID;
    char path[MIME_PATH_MAX];
    pthread_mutex_lock(&vm->fs_lock);
    mime_strlcpy(path, fh->host_path, sizeof(path));
    uint32_t volume = fh->volume;
    pthread_mutex_unlock(&vm->fs_lock);
    return sd_nearest(vm, volume, path, buf, capacity, up, result);
}

static uint64_t fs_set_sd(MimeVm *vm, MimeFsHandle *fh, uint64_t pa, uint64_t length)
{
    const void *buf = length ? mime_vm_phys(vm, pa, length) : NULL;
    if (length > SD_MAX_BYTES || (length && !buf))
        return MIME_HC_STATUS_INVALID;
    char path[MIME_PATH_MAX];
    pthread_mutex_lock(&vm->fs_lock);
    mime_strlcpy(path, fh->host_path, sizeof(path));
    uint32_t volume = fh->volume;
    pthread_mutex_unlock(&vm->fs_lock);

    sd_changed();
    mime_fswatch_self(path, MIME_FSWATCH_MODIFY);
    uint64_t status = MIME_HC_STATUS_OK;
    struct stat st;
    if (lstat(path, &st) != 0) {
        status = errno_status(errno);
    } else {
        bool stored = false;
        if (volume == MIME_FS_VOLUME_SYSTEM) {
            if (length)
                stored = sd_set_attribute(path, buf, length) == 0;
            else
                sd_remove_attribute(path);
        }
        pthread_mutex_lock(&g_sd_lock);
        g_sd_generation++;
        if (stored || !length)
            sd_memory_forget(&st);
        else
            sd_memory_set(&st, buf, (uint32_t)length);
        pthread_mutex_unlock(&g_sd_lock);
    }
    mime_fswatch_self(path, MIME_FSWATCH_MODIFY);
    return status;
}

/* the entry of a directory that has the name in other letters, with its spelling in found. */
bool mime_fs_find_entry(const char *dir, const char *leaf, char *found, size_t size)
{
    if (!size || strlen(leaf) >= size) {
        errno = ENAMETOOLONG;
        return false;
    }
    bool known;
    found[0] = 0;
    if (mime_dir_spelling(dir, leaf, found, &known))
        return true;
    /* Cache maintenance can leave errno set even on a definitive miss. */
    if (known) {
        errno = ENOENT;
        return false;
    }
    DIR *d = opendir_quiet(dir);
    if (!d)
        return false;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(d);
        if (!e)
            break;
        if (strlen(e->d_name) == strlen(leaf) && mime_names_same(e->d_name, leaf)) {
            mime_strlcpy(found, e->d_name, size);
            break;
        }
    }
    int scan_error = errno;
    int close_status = closedir(d);
    if (found[0])
        return true;
    if (!scan_error && close_status != 0)
        scan_error = errno;
    errno = scan_error ? scan_error : ENOENT;
    return false;
}

/* the handle with the number, for the code that works on two of them. */
MimeFsHandle *mime_fs_handle(MimeVm *vm, uint64_t h)
{
    return get_handle(vm, h);
}

typedef struct RenameSync {
    JournalSyncError *error;
    int parent_fd;
    bool passport;
} RenameSync;

/*
 * renames a file or directory relative to another handle. case-insensitive replacements use the existing
 * spelling; renaming the same entry uses the requested spelling to support case changes. update open handle
 * paths for the entry and its descendants.
 */
static uint64_t rename_locked(MimeVm *vm, const uint64_t a[8], RenameSync *sync)
{
    MimeFsHandle *src = get_handle(vm, a[1]), *dir = a[2] ? get_handle(vm, a[2]) : nullptr;
    /* no directory handle is a new name in the file's own directory. */
    if (!src || !src->host_path || (a[2] && (!dir || !dir->is_dir || src->volume != dir->volume || !dir->host_path)))
        return MIME_HC_STATUS_INVALID;
    char own_dir[MIME_PATH_MAX];
    if (!dir) {
        mime_strlcpy(own_dir, src->host_path, sizeof(own_dir));
        char *slash = strrchr(own_dir, '/');
        if (!slash)
            return MIME_HC_STATUS_INVALID;
        if (slash == own_dir)
            slash++;
        *slash = 0;
    }
    const char *dir_path = dir ? dir->host_path : own_dir;
    const uint16_t *wide = a[4] && a[4] < 256 ? mime_vm_phys(vm, a[3], a[4] * 2) : nullptr;
    if (!wide)
        return MIME_HC_STATUS_INVALID;
    char leaf[1024];
    mime_utf16_to_utf8(leaf, sizeof(leaf), wide, a[4]);
    if (!leaf[0] || strchr(leaf, '/') || !strcmp(leaf, ".") || !strcmp(leaf, ".."))
        return MIME_HC_STATUS_INVALID;
    bool replace = (a[5] & MIME_FS_RENAME_REPLACE) != 0;

    struct stat from;
    if (lstat(src->host_path, &from) != 0)
        return errno_status(errno);
    /* A replaced open descriptor can outlive the directory entry. Do not
     * move a different file subsequently installed at its old path. */
    struct stat opened;
    if (fstat(src->fd, &opened) != 0)
        return errno_status(errno);
    if (opened.st_dev != from.st_dev || opened.st_ino != from.st_ino)
        return MIME_HC_STATUS_NOT_FOUND;
    char target[MIME_PATH_MAX], found[1024] = "";
    mime_path_join(target, sizeof(target), dir_path, leaf);
    struct stat there;
    bool exists = lstat(target, &there) == 0;
    if (!exists && errno != ENOENT)
        return errno_status(errno);
    /* a case-insensitive host finds another file under the new spelling too, so its own is looked up. */
    if (!exists || !(there.st_dev == from.st_dev && there.st_ino == from.st_ino)) {
        if (!mime_fs_find_entry(dir_path, leaf, found, sizeof(found)) && errno != ENOENT)
            return errno_status(errno);
        if (found[0]) {
            char twin[MIME_PATH_MAX];
            struct stat other;
            mime_path_join(twin, sizeof(twin), dir_path, found);
            bool present = lstat(twin, &other) == 0;
            if (!present && errno != ENOENT)
                return errno_status(errno);
            if (present && (!exists || (other.st_dev == there.st_dev && other.st_ino == there.st_ino))) {
                exists = true;
                there = other;
                if (!(there.st_dev == from.st_dev && there.st_ino == from.st_ino))
                    mime_strlcpy(target, twin, sizeof(target));
            }
        }
    }
    bool same = exists && there.st_dev == from.st_dev && there.st_ino == from.st_ino;
    if (exists && !same) {
        if (!replace)
            return MIME_HC_STATUS_EXISTS;
        /* a directory is never replaced, and neither is a file by a directory. */
        if (S_ISDIR(there.st_mode) || S_ISDIR(from.st_mode))
            return MIME_HC_STATUS_ACCESS_DENIED;
    }
    if (!strcmp(src->host_path, target))
        return MIME_HC_STATUS_OK;
    if (mime_boot_directory_protected(&from))
        return MIME_HC_STATUS_ACCESS_DENIED;
    size_t from_length = strlen(src->host_path);
    if (S_ISDIR(from.st_mode) && !strncmp(target, src->host_path, from_length) && target[from_length] == '/')
        return MIME_HC_STATUS_INVALID;
    MimeFsTimes times = {};
    MimeFsStat known;
    if (src->fd >= 0 && mime_fs_fstat(src->fd, &known) == 0)
        mime_fs_times(src->host_path, src->fd, &known, &times);
    bool private_target = src->volume == MIME_FS_VOLUME_SYSTEM && is_private_registry(vm, target);
    /* Reserve before rename. A private registry replacement may publish before
     * its parent sync reports an error, so retain that error on the moved handle. */
    JournalSyncError *error_slot = private_target ? malloc(sizeof(*error_slot)) : nullptr;
    if (private_target && !error_slot)
        return MIME_HC_STATUS_NO_MEMORY;
    int parent_fd = -1;
    if (private_target) {
        parent_fd = open_parent(target);
        if (parent_fd < 0) {
            free(error_slot);
            return errno_status(errno);
        }
    }
    mime_fswatch_self(src->host_path, MIME_FSWATCH_MOVE_FROM);
    mime_fswatch_self(target, MIME_FSWATCH_MOVE_TO);
    if (rename(src->host_path, target) != 0) {
        int error = errno;
        mime_fswatch_self(src->host_path, MIME_FSWATCH_UNDO_MOVE);
        mime_fswatch_self(target, MIME_FSWATCH_UNDO_MOVE);
        if (parent_fd >= 0)
            close(parent_fd);
        free(error_slot);
        return errno_status(error);
    }
    pthread_mutex_lock(&g_sd_lock);
    g_sd_generation++;
    if (exists && !same && there.st_nlink <= 1)
        sd_memory_forget(&there);
    pthread_mutex_unlock(&g_sd_lock);
    if (exists && !same && there.st_nlink <= 1)
        mime_fs_times_forget(&there);
    /* the file keeps its creation time, and its change time is now. a name it takes that lost a file lately gets that file's. */
    if (src->fd >= 0) {
        uint64_t tunneled, now = mime_fs_now();
        if (times.creation)
            mime_fs_tunnel_add(src->host_path, times.creation);
        bool tunnel = !exists && mime_fs_tunnel_take(target, &tunneled);
        mime_fs_times_set(target, src->fd, tunnel ? &tunneled : nullptr, &now);
    }
    char *old = mime_xstrdup(src->host_path);
    pthread_mutex_lock(&vm->fs_lock);
    for (uint32_t i = 0; i < vm->fs_handle_slots; i++) {
        MimeFsHandle *fh = *mime_fs_handle_slot(vm, i);
        if (!fh || !fh->host_path)
            continue;
        if (exists && !same && !strcmp(fh->host_path, target)) {
            /* the replaced file lost its name; delete-on-close must not remove its replacement. */
            fh->delete_on_close = false;
        } else {
            bool prefix = src->is_dir ? !strncasecmp(fh->host_path, old, from_length)
                                      : !strncmp(fh->host_path, old, from_length);
            if (!prefix || (fh->host_path[from_length] != '/' && fh->host_path[from_length]))
                continue;
            char moved[MIME_PATH_MAX];
            snprintf(moved, sizeof(moved), "%s%s", target, fh->host_path + from_length);
            char *previous = fh->host_path;
            fh->host_path = mime_xstrdup(moved);
            free(previous);
        }
    }
    pthread_mutex_unlock(&vm->fs_lock);
    free(old);

    if (private_target) {
        error_slot->file = src;
        sync->error = error_slot;
        sync->passport = !strcasecmp(leaf, "passport.wrap");
        sync->parent_fd = parent_fd;
    }
    return MIME_HC_STATUS_OK;
}

static uint64_t fs_rename(MimeVm *vm, const uint64_t a[8])
{
    RenameSync pending = {};
    pthread_rwlock_wrlock(&g_namespace_lock);
    uint64_t status = rename_locked(vm, a, &pending);
    pthread_rwlock_unlock(&g_namespace_lock);
    if (!pending.error)
        return status;

    /* A moved journal reports durability errors on its handle. The passport
     * operation also returns the parent sync status directly. */
    if (pending.parent_fd >= 0) {
        status = flush_fd(pending.parent_fd);
        close(pending.parent_fd);
    }
    if (status != MIME_HC_STATUS_OK)
        remember_journal_error(pending.error, pending.error->file, status);
    else
        free(pending.error);
    return pending.passport ? status : MIME_HC_STATUS_OK;
}

/*
 * appends are written through a second descriptor of the file opened with O_APPEND, so the kernel puts every write at
 * the end under the file's own lock: guest writers and host programs that append alike cannot get in each other's
 * way. the offset the data went to is where the descriptor's position ended up, less what was written.
 */
static int open_append_fd(const MimeFsHandle *fh)
{
    int access = fcntl(fh->fd, F_GETFL);
    if (access < 0)
        return -1;
    if ((access & O_ACCMODE) == O_RDONLY) {
        errno = EACCES;
        return -1;
    }
#ifdef __linux__
    char path[64];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fh->fd);
#else
    char path[MIME_PATH_MAX];
    if (fcntl(fh->fd, F_GETPATH, path) < 0)
        return -1;
#endif
    int fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat original, reopened;
    if (fstat(fh->fd, &original) < 0 || fstat(fd, &reopened) < 0 ||
        original.st_dev != reopened.st_dev || original.st_ino != reopened.st_ino) {
        close(fd);
        errno = ESTALE;
        return -1;
    }
    return fd;
}

/* the bytes written, or -1 with errno set. */
static ssize_t append_write(MimeFsHandle *fh, const void *buf, size_t length, uint64_t *start)
{
    ssize_t done = -1;
    pthread_mutex_lock(&fh->append_lock);
    if (!fh->append_tried) {
        fh->append_fd = open_append_fd(fh);
        fh->append_tried = fh->append_fd >= 0;
    }
    if (fh->append_tried) {
        do {
            done = write(fh->append_fd, buf, length);
        } while (done < 0 && errno == EINTR);
        if (done > 0) {
            off_t end = lseek(fh->append_fd, 0, SEEK_CUR);
            *start = end >= done ? (uint64_t)(end - done) : UINT64_MAX;
        }
    }
    int saved = errno;
    pthread_mutex_unlock(&fh->append_lock);
    errno = saved;
    return done;
}

static uint64_t dispatch_fs_hcall(MimeVm *vm, uint64_t nr, uint64_t regs[8])
{
    uint64_t status = MIME_HC_STATUS_OK;
    uint64_t a[8]; /* arguments, regs[1] doubles as the result. */
    memcpy(a, regs, sizeof(a));
    regs[1] = 0;
    switch (nr) {
    case MIME_HC_FS_OPEN: {
        MimeFsOpen *req = mime_vm_phys(vm, a[1], sizeof(MimeFsOpen));
        status = req ? fs_open(vm, req) : MIME_HC_STATUS_INVALID;
        break;
    }
    case MIME_HC_GENUINE_OPEN: {
        /* microsoft's copy of a manifest entry, which the host keeps open, as a read-only handle the guest reads. */
        MimeFsInfo *info = mime_vm_phys(vm, a[2], sizeof(MimeFsInfo));
        char path[MIME_PATH_MAX];
        int fd = info ? mime_genuine_dup((uint32_t)a[1], path, sizeof(path)) : -1;
        if (fd < 0) {
            status = MIME_HC_STATUS_NOT_FOUND;
            break;
        }
        MimeFsStat ms;
        if (mime_fs_fstat(fd, &ms) != 0) {
            close(fd);
            status = MIME_HC_STATUS_NOT_FOUND;
            break;
        }
        MimeFsHandle *fh = mime_xcalloc(1, sizeof(*fh));
        fh->fd = fd;
        fh->volume = MIME_FS_VOLUME_GENUINE;
        fh->no_access_update = true;
        fh->host_path = mime_xstrdup(path);
        uint64_t h = alloc_handle(vm, fh);
        if (!h) {
            close(fd);
            free(fh->host_path);
            free(fh);
            status = MIME_HC_STATUS_NO_MEMORY;
            break;
        }
        const char *name = strrchr(path, '/');
        fill_info(&ms, path, fd, name ? name + 1 : path, info);
        regs[1] = h;
        break;
    }
    case MIME_HC_FS_CLOSE:
        pthread_rwlock_wrlock(&g_namespace_lock);
        free_handle(vm, a[1], true);
        pthread_rwlock_unlock(&g_namespace_lock);
        break;
    case MIME_HC_FS_FLUSH: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        if (!fh) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        if (fh->is_link)
            return MIME_HC_STATUS_OK;
        /* the flush takes milliseconds and the other files must not wait for it, so it runs on a duplicate. */
        int fd = dup(fh->fd);
        if (fd < 0) {
            status = errno_status(errno);
            break;
        }
        status = flush_fd(fd);
        close(fd);
        if (status == MIME_HC_STATUS_OK)
            status = journal_sync_status(fh, false);
        return status;
    }
    case MIME_HC_FS_READ:
    case MIME_HC_FS_APPEND:
    case MIME_HC_FS_WRITE: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        void *buf = mime_vm_phys(vm, a[3], a[4]);
        void *actual = nr == MIME_HC_FS_APPEND && a[5] ? mime_vm_phys(vm, a[5], sizeof(uint64_t)) : nullptr;
        if (!fh || !buf || (nr == MIME_HC_FS_APPEND && a[5] && !actual)) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        if (fh->is_link) {
            status = nr == MIME_HC_FS_READ ? MIME_HC_STATUS_OK : MIME_HC_STATUS_ACCESS_DENIED;
            break;
        }
        if (fh->is_dir) {
            status = MIME_HC_STATUS_IS_DIRECTORY;
            break;
        }
        if (nr != MIME_HC_FS_READ) {
            status = journal_sync_status(fh, false);
            if (status != MIME_HC_STATUS_OK)
                break;
            mime_fswatch_self(fh->host_path, MIME_FSWATCH_MODIFY);
        }
        MimeFsStat before = {};
        MimeFsTimes kept = {};
        /* like ntfs, a file that is written is one to archive again. */
        if (nr != MIME_HC_FS_READ && !fh->archived) {
            fh->archived = true;
            if (mime_fs_fstat(fh->fd, &before) == 0) {
                mime_fs_times(fh->host_path, fh->fd, &before, &kept);
                if (kept.has_attributes && !(kept.attributes & FILE_ATTRIBUTE_ARCHIVE))
                    mime_fs_attributes_set(fh->host_path, fh->fd, kept.attributes | FILE_ATTRIBUTE_ARCHIVE);
            }
        }
        bool keeping = nr != MIME_HC_FS_READ && (fh->frozen & (MIME_FS_TIME_WRITE | MIME_FS_TIME_CHANGE)) &&
                       mime_fs_fstat(fh->fd, &before) == 0;
        if (keeping)
            mime_fs_times(fh->host_path, fh->fd, &before, &kept);
        ssize_t n;
        if (nr == MIME_HC_FS_READ) {
            do {
                n = pread(fh->fd, buf, (size_t)a[4], (off_t)a[2]);
            } while (n < 0 && errno == EINTR);
        } else if (nr == MIME_HC_FS_APPEND) {
            uint64_t start = 0;
            n = append_write(fh, buf, (size_t)a[4], &start);
            int error = errno;
            if (actual) {
                uint64_t count = n > 0 ? (uint64_t)n : 0;
                memcpy(actual, &count, sizeof(count));
            }
            mime_fswatch_self(fh->host_path, MIME_FSWATCH_MODIFY);
            if (n > 0) {
                if (keeping)
                    times_after_write(fh, &before, &kept);
                mime_fs_touch_access(fh, false);
                if ((uint64_t)n < a[4])
                    mime_warn("fs: append of %llu bytes to %s stopped after %lld bytes", (unsigned long long)a[4],
                              fh->host_path, (long long)n);
            }
            if (n < 0)
                status = errno_status(error);
            else if (!actual && (uint64_t)n != a[4])
                status = MIME_HC_STATUS_IO_ERROR;
            else
                regs[1] = start;
            break;
        } else {
            n = 0;
            if (a[4] > 1 && fault_hits(fh->host_path)) {
                n = pwrite(fh->fd, buf, (size_t)(a[4] / 2), (off_t)a[2]);
                mime_warn("fs: write of %llu bytes at %llu to %s cut to %lld bytes", (unsigned long long)a[4],
                          (unsigned long long)a[2], fh->host_path, (long long)n);
            } else {
                /* a write that comes back short is asked again for the rest: the guest takes a short count for a full disk. */
                while ((uint64_t)n < a[4]) {
                    ssize_t part = pwrite(fh->fd, (const char *)buf + n, (size_t)(a[4] - (uint64_t)n),
                                          (off_t)(a[2] + (uint64_t)n));
                    if (part < 0 && errno == EINTR)
                        continue;
                    if (part == 0)
                        errno = ENOSPC;
                    if (part <= 0) {
                        if (part < 0 && n == 0)
                            n = -1;
                        break;
                    }
                    n += part;
                }
                if (n >= 0 && (uint64_t)n < a[4])
                    mime_warn("fs: write of %llu bytes at %llu to %s stopped after %lld bytes: %s", (unsigned long long)a[4],
                              (unsigned long long)a[2], fh->host_path, (long long)n, strerror(errno));
            }
            mime_fswatch_self(fh->host_path, MIME_FSWATCH_MODIFY);
            if (n > 0) {
                if (keeping)
                    times_after_write(fh, &before, &kept);
                mime_fs_touch_access(fh, false);
            }
        }
        if (n < 0)
            status = errno_status(errno);
        else
            regs[1] = (uint64_t)n;
        break;
    }
    case MIME_HC_FS_VOLUME_QUERY: {
        MimeFsVolumeInfo *info = mime_vm_phys(vm, a[2], sizeof(*info));
        char root[MIME_PATH_MAX];
        if (!info || !mime_fs_volume_root(vm, (uint32_t)a[1], root, sizeof(root))) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        /* the volume of the file asked about, so Z:\home tells the free space of /home and not of /. */
        MimeFsHandle *fh = get_handle(vm, a[3]);
        struct statfs volume;
        if ((fh && fh->volume == a[1] && fh->fd >= 0 ? fstatfs(fh->fd, &volume) : statfs(root[0] ? root : "/", &volume)) != 0) {
            status = errno_status(errno);
            break;
        }
        memset(info, 0, sizeof(*info));
        info->total_units = volume.f_blocks;
        info->available_units = volume.f_bavail;
        info->free_units = volume.f_bfree;
        info->bytes_per_unit = volume.f_bsize;
        break;
    }
    case MIME_HC_FS_QUERY: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        MimeFsInfo *info = mime_vm_phys(vm, a[2], sizeof(MimeFsInfo));
        MimeFsStat st;
        if (!fh || !info) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        if (mime_fs_fstat(fh->fd, &st) != 0) {
            status = errno_status(errno);
            break;
        }
        const char *name = strrchr(fh->host_path, '/');
        fill_info(&st, fh->host_path, fh->fd, name ? name + 1 : fh->host_path, info);
        break;
    }
    case MIME_HC_FS_READDIR: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        if (fh && fh->is_link) {
            regs[1] = 0;
            break;
        }
        /* batch directory entries to avoid one guest exit per entry. */
        uint64_t want = a[4] ? MIME_MIN(a[4], 64u) : 1;
        MimeFsDirEntry *de = mime_vm_phys(vm, a[3], want * sizeof(MimeFsDirEntry));
        if (!fh || !de || !fh->is_dir) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        if (a[2] == 0 || !fh->dir_loaded) {
            uint16_t filter[260];
            if (a[6] > MIME_ARRAY_COUNT(filter) || (a[6] && !a[5])) {
                status = MIME_HC_STATUS_INVALID;
                break;
            }
            uint32_t len = (uint32_t)a[6];
            if (len) {
                const void *src = mime_vm_phys(vm, a[5], len * sizeof(*filter));
                if (!src) {
                    status = MIME_HC_STATUS_INVALID;
                    break;
                }
                memcpy(filter, src, len * sizeof(*filter));
            }
            free_dir_entries(fh);
            fh->dir_count = 0;
            fh->dir_loaded = false;
            status = load_dir(vm, fh, filter, len);
            if (status != MIME_HC_STATUS_OK)
                break;
            fh->dir_loaded = true;
        }
        uint64_t n = 0;
        if (fh->dir_entries) {
            CompactDirList *list = fh->dir_entries;
            while (n < want && a[2] + n < fh->dir_count) {
                const CompactDirEntry *e = &list->entries[a[2] + n];
                MimeFsDirEntry *out = &de[n];
                memset(out, 0, sizeof(*out));
                out->info = e->info;
                out->name_chars = e->name_chars;
                if (e->name_chars)
                    memcpy(out->name, list->names + e->name_off, e->name_chars * sizeof(uint16_t));
                n++;
            }
            if (a[2] + n >= fh->dir_count)
                free_dir_entries(fh);
        }
        regs[1] = n;
        break;
    }
    case MIME_HC_FS_SET_SIZE: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        if (!fh || fh->is_dir || fh->is_link)
            status = MIME_HC_STATUS_INVALID;
        else {
            mime_fswatch_self(fh->host_path, MIME_FSWATCH_MODIFY);
            MimeFsStat before = {};
            MimeFsTimes kept = {};
            bool keeping = (fh->frozen & (MIME_FS_TIME_WRITE | MIME_FS_TIME_CHANGE)) && mime_fs_fstat(fh->fd, &before) == 0;
            if (keeping)
                mime_fs_times(fh->host_path, fh->fd, &before, &kept);
            if (ftruncate(fh->fd, (off_t)a[2]) != 0) {
                status = errno_status(errno);
            } else if (keeping) {
                times_after_write(fh, &before, &kept);
            } else {
                /* a size set is a write even when the size stays, which the host would not count. */
                struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_nsec = UTIME_NOW}};
                clock_gettime(CLOCK_REALTIME, &times[1]);
                futimens(fh->fd, times);
            }
            mime_fswatch_self(fh->host_path, MIME_FSWATCH_MODIFY);
        }
        break;
    }
    case MIME_HC_FS_SPARSE: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        status = fh ? fs_sparse(vm, fh, a[2], a[3], a[4], a[5], a[6], &regs[1]) : MIME_HC_STATUS_INVALID;
        break;
    }
    case MIME_HC_FS_SET_BASIC: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        status = fh ? fs_set_basic(vm, fh, a[2]) : MIME_HC_STATUS_INVALID;
        if (status == MIME_HC_STATUS_OK && fh->host_path)
            mime_fswatch_self(fh->host_path, MIME_FSWATCH_MODIFY);
        break;
    }
    case MIME_HC_FS_WATCH: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        status = fh && fh->is_dir && fh->host_path ? mime_fswatch_add(vm, fh->host_path, (uint32_t)a[2], (uint32_t)a[3], a[4] != 0)
                                                    : MIME_HC_STATUS_INVALID;
        break;
    }
    case MIME_HC_FS_UNWATCH:
        mime_fswatch_remove((uint32_t)a[1]);
        break;
    case MIME_HC_FS_CHANGES:
        status = mime_fswatch_fetch(vm, a[1], a[2], &regs[1]);
        break;
    case MIME_HC_FS_GET_SD: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        status = fh ? fs_get_sd(vm, fh, a[2], a[3], a[4], &regs[1]) : MIME_HC_STATUS_INVALID;
        break;
    }
    case MIME_HC_FS_SET_SD: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        status = fh ? fs_set_sd(vm, fh, a[2], a[3]) : MIME_HC_STATUS_INVALID;
        break;
    }
    case MIME_HC_FS_DELETE: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        if (!fh)
            status = MIME_HC_STATUS_INVALID;
        else if (a[2] && fh->is_dir && fh->host_path) {
            struct stat st;
            if (!fstat(fh->fd, &st) && mime_boot_directory_protected(&st))
                status = MIME_HC_STATUS_ACCESS_DENIED;
            else if (!dir_empty(fh->host_path))
                status = MIME_HC_STATUS_NOT_EMPTY;
            else
                fh->delete_on_close = true;
        } else
            fh->delete_on_close = a[2] != 0;
        break;
    }
    case MIME_HC_FS_RENAME:
        status = fs_rename(vm, a);
        break;
    case MIME_HC_FS_LINK: {
        MimeFsHandle *src = get_handle(vm, a[1]), *dir = a[2] ? get_handle(vm, a[2]) : nullptr;
        const uint16_t *wide = a[4] && a[4] < 256 ? mime_vm_phys(vm, a[3], a[4] * 2) : nullptr;
        if (!src || (a[2] && !dir) || !wide) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        char leaf[1024];
        mime_utf16_to_utf8(leaf, sizeof(leaf), wide, a[4]);
        uint32_t flags = (uint32_t)a[5];
        status = mime_fs_link(vm, src, dir, leaf, flags, &regs[1]);
        sd_changed();
        if (status == MIME_HC_STATUS_OK && src->host_path)
            mime_fs_times_changed(src->host_path, src->fd);
        break;
    }
    case MIME_HC_FS_SET_REPARSE:
    case MIME_HC_FS_GET_REPARSE:
    case MIME_HC_FS_DELETE_REPARSE: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        if (!fh) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        if (nr == MIME_HC_FS_GET_REPARSE) {
            status = mime_fs_reparse_get(vm, fh, a[2]);
            break;
        }
        sd_changed();
        status = nr == MIME_HC_FS_SET_REPARSE ? mime_fs_reparse_set(vm, fh, a[2])
                                              : mime_fs_reparse_delete(vm, fh, (uint32_t)a[2]);
        sd_changed();
        if (status == MIME_HC_STATUS_OK && fh->host_path)
            mime_fswatch_self(fh->host_path, MIME_FSWATCH_MODIFY);
        break;
    }
    case MIME_HC_FS_LINKS: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        status = fh ? mime_fs_links(vm, fh, a[2], a[3], &regs[1]) : MIME_HC_STATUS_INVALID;
        break;
    }
    case MIME_HC_FS_MAP: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        pthread_mutex_lock(WINDOW_LOCK(vm));
        status = fh && !fh->is_dir && !fh->is_link ? mime_window_map(vm, fh->fd, (a[2] & MIME_FS_MAP_WRITABLE) != 0, &regs[1])
                                    : MIME_HC_STATUS_INVALID;
        pthread_mutex_unlock(WINDOW_LOCK(vm));
        if (fh && status == MIME_HC_STATUS_OK && !fh->no_access_update) {
            /* Window mapping can wait for other vCPUs. Only the timestamp
             * notification needs a stable path. */
            pthread_rwlock_rdlock(&g_namespace_lock);
            mime_fs_touch_access(fh, false);
            pthread_rwlock_unlock(&g_namespace_lock);
        }
        break;
    }
    case MIME_HC_FS_WARM:
#ifdef __linux__
        pthread_mutex_lock(WINDOW_LOCK(vm));
        mime_window_warm(vm, a[1]);
        pthread_mutex_unlock(WINDOW_LOCK(vm));
#endif
        break;
    case MIME_HC_FS_WINDOW_LOST:
#ifdef __linux__
        status = mime_window_lost(vm, a[1]);
#else
        status = MIME_HC_STATUS_UNSUPPORTED;
#endif
        break;
    case MIME_HC_FS_UNMAP:
        pthread_mutex_lock(WINDOW_LOCK(vm));
        status = mime_window_unmap(vm, a[1]);
        pthread_mutex_unlock(WINDOW_LOCK(vm));
        break;
    case MIME_HC_FS_DRIVES:
        status = mime_fs_drives(vm, a[1], a[2], &regs[1]);
        break;
    case MIME_HC_FS_SYNC: {
        /* flush guest writes to the disk beyond the host page cache, at shutdown or for a volume flush. Z: spans every mount. */
        if (a[1] == MIME_FS_VOLUME_HOST) {
            sync();
            break;
        }
        char root[MIME_PATH_MAX];
        if (!mime_fs_volume_root(vm, (uint32_t)a[1], root, sizeof(root))) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        int fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) {
            status = errno_status(errno);
            break;
        }
#ifdef __linux__
        status = syncfs(fd) == 0 ? MIME_HC_STATUS_OK : errno_status(errno);
#else
        sync();
#endif
        close(fd);
        break;
    }
    default:
        status = MIME_HC_STATUS_UNSUPPORTED;
        break;
    }
    return status;
}

uint64_t mime_fs_hcall(MimeVm *vm, uint64_t nr, uint64_t regs[8])
{
    switch (nr) {
    case MIME_HC_FS_RENAME:
    case MIME_HC_FS_CLOSE:
    case MIME_HC_FS_MAP:
        /* These take the lock only for the part that uses the namespace. */
    case MIME_HC_FS_FLUSH:
    case MIME_HC_FS_SYNC:
    case MIME_HC_FS_WARM:
    case MIME_HC_FS_WINDOW_LOST:
    case MIME_HC_FS_UNMAP:
    case MIME_HC_FS_DRIVES:
    case MIME_HC_FS_VOLUME_QUERY:
    case MIME_HC_FS_UNWATCH:
    case MIME_HC_FS_CHANGES:
        return dispatch_fs_hcall(vm, nr, regs);
    case MIME_HC_FS_LINK:
    case MIME_HC_FS_SET_REPARSE:
    case MIME_HC_FS_DELETE_REPARSE:
        pthread_rwlock_wrlock(&g_namespace_lock);
        break;
    default:
        /* Includes opens through handle publication. Creation uses O_EXCL
         * or mkdir, so concurrent opens cannot replace an existing entry. */
        pthread_rwlock_rdlock(&g_namespace_lock);
        break;
    }
    uint64_t status = dispatch_fs_hcall(vm, nr, regs);
    pthread_rwlock_unlock(&g_namespace_lock);
    return status;
}

void mime_fs_close_all(MimeVm *vm)
{
    mime_fswatch_stop();
    mime_fs_drives_stop();
    for (uint32_t i = 0; i < vm->fs_handle_slots; i++) {
        MimeFsHandle *fh = get_handle(vm, i + 1);
        if (fh) {
            fh->delete_on_close = false;
            free_handle(vm, i + 1, false);
        }
    }
    pthread_mutex_lock(WINDOW_LOCK(vm));
    mime_window_unmap_all(vm);
    pthread_mutex_unlock(WINDOW_LOCK(vm));
}
