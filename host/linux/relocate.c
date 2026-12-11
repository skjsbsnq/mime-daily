#include "../instance.h"
#include "../mime_cli.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/openat2.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define DRIVE "drive_c"
#define DESTINATION "com.vexcited.mime"
#define LINK_TARGET "../" DESTINATION "/" DRIVE

static int owned_directory(int parent, const char *name)
{
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_uid == geteuid() && !(st.st_mode & 022))
            return fd;
        close(fd);
        errno = EPERM;
    }
    return -1;
}

static bool same_inode(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

/* Verify relative links with parent components against the actual tree: an
 * earlier component may itself be a link, so lexical depth is insufficient. */
static bool check_links(int root, int fd, const char *parent, dev_t device)
{
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return false;
    }
    bool ok = false;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        struct stat st;
        if (fstatat(fd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0)
            break;
        if (S_ISDIR(st.st_mode)) {
            char child[MIME_PATH_MAX];
            int n = snprintf(child, sizeof(child), "%s%s/", parent, entry->d_name);
            if (n < 0 || n >= (int)sizeof(child)) {
                errno = ENAMETOOLONG;
                break;
            }
            if (st.st_dev != device) {
                errno = EXDEV;
                break;
            }
            int subdir = openat(fd, entry->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (subdir < 0 || !check_links(root, subdir, child, device))
                break;
        } else if (S_ISLNK(st.st_mode)) {
            char target[MIME_PATH_MAX], path[MIME_PATH_MAX * 2];
            ssize_t n = readlinkat(fd, entry->d_name, target, sizeof(target));
            if (n < 0)
                break;
            if (n >= (ssize_t)sizeof(target)) {
                errno = ENAMETOOLONG;
                break;
            }
            target[n] = 0;
            if (target[0] == '/')
                continue;
            const char *part = target;
            while (*part) {
                size_t length = strcspn(part, "/");
                if (length == 2 && part[0] == '.' && part[1] == '.')
                    break;
                part += length;
                if (*part)
                    part++;
            }
            if (!*part)
                continue;
            snprintf(path, sizeof(path), "%s%s", parent, target);
            struct open_how how = {.flags = O_PATH | O_CLOEXEC, .resolve = RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS};
            int resolved = syscall(SYS_openat2, root, path, &how, sizeof(how));
            if (resolved < 0) {
                mime_error("cannot preserve link %s%s -> %s across relocation", parent, entry->d_name, target);
                errno = EXDEV;
                break;
            }
            close(resolved);
        }
    }
    int error = errno;
    closedir(dir);
    errno = error;
    return ok;
}

/* The journal is a second hard link to the compatibility symlink. Its name binds it to the
 * original drive inode. The exchange moves the entire tree and installs the old name atomically.
 * The two possible layouts determine whether a retry still needs to exchange. */
static bool exchange_drive(int legacy, int dest, bool restore)
{
    struct stat old, next = {}, device;
    if (fstatat(legacy, DRIVE, &old, AT_SYMLINK_NOFOLLOW) < 0 || fstat(dest, &device) < 0)
        return false;
    bool present = fstatat(dest, DRIVE, &next, AT_SYMLINK_NOFOLLOW) == 0;
    if (!present && errno != ENOENT)
        return false;
    bool moved = S_ISLNK(old.st_mode) && present && S_ISDIR(next.st_mode);
    const struct stat *drive = moved ? &next : &old;
    if (!S_ISDIR(drive->st_mode) || drive->st_uid != geteuid() ||
        (!moved && present && !S_ISLNK(next.st_mode))) {
        errno = EEXIST;
        return false;
    }
    if (drive->st_dev != device.st_dev) {
        errno = EXDEV;
        return false;
    }
    bool needs_exchange = restore ? moved : !moved;
    if (needs_exchange) {
        int root = openat(moved ? dest : legacy, DRIVE, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (root < 0)
            return false;
        struct stat opened;
        int scan = -1;
        if (fstat(root, &opened) == 0) {
            if (same_inode(&opened, drive))
                scan = dup(root);
            else
                errno = ESTALE;
        }
        bool safe = scan >= 0 && check_links(root, scan, "", drive->st_dev);
        int error = errno;
        close(root);
        if (!safe) {
            errno = error;
            return false;
        }
    }
    char journal[96];
    snprintf(journal, sizeof(journal), ".mime-relocate-%jx-%jx", (uintmax_t)drive->st_dev, (uintmax_t)drive->st_ino);
    struct stat token;
    if (fstatat(dest, journal, &token, AT_SYMLINK_NOFOLLOW) < 0) {
        if (errno != ENOENT)
            return false;
        if (present) {
            errno = EEXIST;
            return false;
        }
        if (restore)
            return fsync(dest) == 0;
        if (symlinkat(LINK_TARGET, dest, journal) < 0 ||
            fstatat(dest, journal, &token, AT_SYMLINK_NOFOLLOW) < 0)
            return false;
    }
    char target[sizeof(LINK_TARGET)];
    ssize_t n = readlinkat(dest, journal, target, sizeof(target));
    if (!S_ISLNK(token.st_mode) || token.st_uid != geteuid() || n != (ssize_t)(sizeof(LINK_TARGET) - 1) ||
        memcmp(target, LINK_TARGET, sizeof(LINK_TARGET) - 1) ||
        (present && !same_inode(moved ? &old : &next, &token))) {
        errno = EEXIST;
        return false;
    }
    if (!present && !restore && linkat(dest, journal, dest, DRIVE, 0) < 0)
        return false;
    if (fsync(dest) < 0)
        return false;
    if (needs_exchange) {
        struct stat legacy_entry, dest_entry;
        if (fstatat(legacy, DRIVE, &legacy_entry, AT_SYMLINK_NOFOLLOW) < 0 ||
            fstatat(dest, DRIVE, &dest_entry, AT_SYMLINK_NOFOLLOW) < 0)
            return false;
        if (!same_inode(moved ? &dest_entry : &legacy_entry, drive) ||
            !same_inode(moved ? &legacy_entry : &dest_entry, &token)) {
            errno = ESTALE;
            return false;
        }
        if (renameat2(legacy, DRIVE, dest, DRIVE, RENAME_EXCHANGE) < 0)
            return false;
    }
    /* Sync even on retries, including a retry after an earlier sync failure. */
    if (fsync(legacy) < 0 || fsync(dest) < 0)
        return false;
    if (restore) {
        if ((present && unlinkat(dest, DRIVE, 0) < 0) || fsync(dest) < 0 ||
            unlinkat(dest, journal, 0) < 0 || fsync(dest) < 0)
            return false;
    }
    return true;
}

int mime_cmd_relocate_drive(const MimePaths *paths, int argc, char **argv)
{
    bool restore = argc == 1 && !strcmp(argv[0], "--restore");
    if (argc && !restore) {
        mime_error("usage: mime relocate-drive [--restore]");
        return 2;
    }
    int lock = mime_instance_lock(paths, nullptr);
    if (lock < 0) {
        mime_error("drive relocation requires the machine to be stopped and the user lock available");
        return 1;
    }
    int base = -1, legacy = -1, dest = -1;
    bool ok = false;
    char path[MIME_PATH_MAX];
    mime_strlcpy(path, paths->data, sizeof(path));
    char *end = strrchr(path, '/');
    if (!end || strcmp(end, "/mime")) {
        errno = EINVAL;
        goto done;
    }
    *end = 0;
    base = owned_directory(AT_FDCWD, path[0] ? path : "/");
    if (base < 0)
        goto done;
    legacy = owned_directory(base, "mime");
    if (legacy < 0)
        goto done;
    if (!restore && mkdirat(base, DESTINATION, 0700) < 0 && errno != EEXIST)
        goto done;
    dest = owned_directory(base, DESTINATION);
    if (dest < 0) {
        if (restore && errno == ENOENT) {
            struct stat st;
            ok = fstatat(legacy, DRIVE, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode);
        }
        goto done;
    }
    ok = fsync(base) == 0 && exchange_drive(legacy, dest, restore);
done:
    if (!ok)
        mime_error("cannot finish C drive %s: %s (retry the same command to reconcile its recorded state)", restore ? "restore" : "relocation", strerror(errno));
    if (dest >= 0)
        close(dest);
    if (legacy >= 0)
        close(legacy);
    if (base >= 0)
        close(base);
    close(lock);
    return ok ? 0 : 1;
}
