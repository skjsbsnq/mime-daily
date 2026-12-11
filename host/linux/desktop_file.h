#ifndef MIME_LINUX_DESKTOP_FILE_H
#define MIME_LINUX_DESKTOP_FILE_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#define MIME_DESKTOP_NAMESPACE "com.vexcited."
#define MIME_MANAGED_MARK "\nX-Mime-Managed=true\n"
#define MIME_ALIAS_OWNER "user.mime.alias"

static inline size_t desktop_alias_identity(char *out, size_t size, const char *name, const struct stat *st)
{
    return snprintf(out, size, "%s:%jx:%jx", name, (uintmax_t)st->st_dev, (uintmax_t)st->st_ino);
}

static inline int desktop_alias_open_owned(int dir, const char *name, const char *id, struct stat *identity)
{
    int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    char actual[512], expected[512];
    ssize_t n = fgetxattr(fd, MIME_ALIAS_OWNER, actual, sizeof(actual));
    bool owned = n >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
                 !(st.st_mode & 022) && (size_t)n == desktop_alias_identity(expected, sizeof(expected), id, &st) &&
                 !memcmp(actual, expected, n);
    if (owned) {
        *identity = st;
        return fd;
    }
    close(fd);
    errno = EPERM;
    return -1;
}

static inline bool desktop_alias_owned(int dir, const char *name, const char *id)
{
    struct stat identity;
    int fd = desktop_alias_open_owned(dir, name, id, &identity);
    if (fd < 0)
        return false;
    close(fd);
    return true;
}

/* escapes backslashes and line breaks in desktop entry values. */
static inline void desktop_escape_value(FILE *f, const char *text)
{
    for (; *text; text++) {
        if (*text == '\\')
            fputs("\\\\", f);
        else if (*text == '\n')
            fputs("\\n", f);
        else if (*text == '\r')
            fputs("\\r", f);
        else
            fputc(*text, f);
    }
}

static inline int desktop_directory(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_uid == geteuid() && !(st.st_mode & 022))
            return fd;
        close(fd);
        errno = EPERM;
    }
    return -1;
}

/* Match a unique key in the main group. Action groups may contain arbitrary keys. */
static inline bool desktop_marker(const char *text, const char *marker)
{
    if (strncmp(text, "[Desktop Entry]\n", sizeof("[Desktop Entry]\n") - 1))
        return false;
    const char *end = strstr(text, "\n[");
    const char *found = strstr(text, marker);
    if (!found || (end && found >= end))
        return false;
    size_t key = (size_t)(strchr(marker, '=') - marker) + 1;
    for (const char *line = strchr(text, '\n'); line && (!end || line < end); line = strchr(line + 1, '\n'))
        if (line != found && !strncmp(line, marker, key))
            return false;
    return true;
}

/* 0 absent, 1 owned with the expected marker, -1 conflict or read error. */
static inline int desktop_inspect(int dir, const char *name, const char *marker, char **contents, struct stat *identity)
{
    int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT ? 0 : -1;
    struct stat st;
    char *text = nullptr;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 022) &&
        st.st_size > 0 && st.st_size <= 256 * 1024) {
        size_t size = (size_t)st.st_size;
        text = malloc(size + 1);
        size_t used = 0;
        while (text && used < size) {
            ssize_t n = read(fd, text + used, size - used);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;
            used += (size_t)n;
        }
        if (text) {
            text[used] = 0;
            if (used != size || strlen(text) != size || !desktop_marker(text, marker)) {
                free(text);
                text = nullptr;
            }
        }
    }
    struct stat current;
    if (text && (fstatat(dir, name, &current, AT_SYMLINK_NOFOLLOW) < 0 ||
                 current.st_dev != st.st_dev || current.st_ino != st.st_ino ||
                 current.st_uid != st.st_uid || current.st_mode != st.st_mode || current.st_size != st.st_size)) {
        free(text);
        text = nullptr;
    }
    close(fd);
    if (!text)
        return -1;
    if (identity)
        *identity = st;
    if (contents)
        *contents = text;
    else
        free(text);
    return 1;
}

static inline int desktop_existing(int dir, const char *name, const char *marker, char **contents)
{
    return desktop_inspect(dir, name, marker, contents, nullptr);
}

/* Move the directory entry out of the way before checking its identity. If
 * another writer won the race, put its file back without replacing any entry. */
static inline int desktop_retire_alias(int dir, const char *name, const char *marker,
                                       const struct stat *expected, const char *replacement)
{
    struct stat owned;
    int original = desktop_alias_open_owned(dir, name, name, &owned);
    if (original < 0)
        return -1;
    if (expected && (owned.st_dev != expected->st_dev || owned.st_ino != expected->st_ino)) {
        close(original);
        errno = ESTALE;
        return -1;
    }
    char temp[80];
    snprintf(temp, sizeof(temp), "/proc/self/fd/%d/.mime-alias-XXXXXX", dir);
    if (!mkdtemp(temp)) {
        close(original);
        return -1;
    }
    const char *base = strrchr(temp, '/') + 1;
    int quarantine = openat(dir, base, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int result = -1;
    if (quarantine >= 0) {
        if (renameat2(dir, name, quarantine, "entry", RENAME_NOREPLACE) == 0) {
            struct stat moved;
            bool same = desktop_inspect(quarantine, "entry", marker, nullptr, &moved) == 1 &&
                        moved.st_dev == owned.st_dev && moved.st_ino == owned.st_ino;
            if (same && (!replacement || linkat(dir, replacement, dir, name, 0) == 0)) {
                if (unlinkat(quarantine, "entry", 0) == 0)
                    result = 1;
                else
                    mime_warn("desktop: retained old %s in applications/%s/entry", name, base);
            } else if (renameat2(quarantine, "entry", dir, name, RENAME_NOREPLACE) == 0) {
                errno = ESTALE;
            } else {
                /* Keep both entries. The caller can report the retained path. */
                mime_warn("desktop: preserved %s in applications/%s/entry", name, base);
            }
        } else if (errno == ENOENT) {
            result = 0;
        }
        close(quarantine);
    }
    int error = errno;
    unlinkat(dir, base, AT_REMOVEDIR);
    close(original);
    errno = error;
    return result;
}

static inline int desktop_remove_alias(int dir, const char *name, const char *marker)
{
    return desktop_retire_alias(dir, name, marker, nullptr, nullptr);
}

static inline int desktop_store_entry(int dir, const char *name, const void *data, size_t length,
                                      const struct stat *replace, const char *alias_marker)
{
    char temp[80];
    snprintf(temp, sizeof(temp), "/proc/self/fd/%d/.mime-entry-XXXXXX", dir);
    int fd = mkostemp(temp, O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t written = 0;
    while (written < length) {
        ssize_t n = write(fd, (const char *)data + written, length - written);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        written += (size_t)n;
    }
    bool ok = written == length;
    if (ok && alias_marker) {
        struct stat st;
        char owner[512];
        ok = fstat(fd, &st) == 0;
        if (ok) {
            size_t n = desktop_alias_identity(owner, sizeof(owner), name, &st);
            ok = n < sizeof(owner) && fsetxattr(fd, MIME_ALIAS_OWNER, owner, n, XATTR_CREATE) == 0;
        }
    }
    ok = close(fd) == 0 && ok;
    const char *base = strrchr(temp, '/') + 1;
    if (ok && alias_marker && replace) {
        int retired = desktop_retire_alias(dir, name, alias_marker, replace, base);
        ok = retired > 0 || (retired == 0 && linkat(dir, base, dir, name, 0) == 0);
    } else if (ok && replace) {
        struct stat current;
        ok = fstatat(dir, name, &current, AT_SYMLINK_NOFOLLOW) == 0 &&
             current.st_dev == replace->st_dev && current.st_ino == replace->st_ino &&
             current.st_uid == replace->st_uid && current.st_mode == replace->st_mode &&
             renameat(dir, base, dir, name) == 0;
    } else if (ok) {
        ok = linkat(dir, base, dir, name, 0) == 0;
    }
    unlinkat(dir, base, 0);
    return ok ? 1 : -1;
}

static inline int desktop_store(int dir, const char *name, const void *data, size_t length,
                                const struct stat *replace)
{
    return desktop_store_entry(dir, name, data, length, replace, nullptr);
}

static inline int desktop_publish(int dir, const char *name, const char *marker, const char *text)
{
    char *old = nullptr;
    struct stat identity;
    int exists = desktop_inspect(dir, name, marker, &old, &identity);
    if (exists < 0)
        return -1;
    bool same = old && !strcmp(old, text);
    free(old);
    bool alias = !strncmp(name, MIME_DESKTOP_NAMESPACE, sizeof(MIME_DESKTOP_NAMESPACE) - 1);
    return same ? 0 : desktop_store_entry(dir, name, text, strlen(text), exists ? &identity : nullptr,
                                           alias ? marker : nullptr);
}
#endif
