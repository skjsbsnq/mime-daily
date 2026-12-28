#include "mime_host.h"

#include <mime/abi.h>

#include <errno.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* resolves an XDG base directory: env var if absolute, else $HOME/<fallback>. */
static void xdg_dir(char *out, size_t size, const char *env, const char *fallback)
{
    const char *value = getenv(env);
    if (value && value[0] == '/') {
        snprintf(out, size, "%s/mime", value);
        return;
    }
    const char *home = getenv("HOME");
    if (!home || !home[0])
        home = "/tmp";
    snprintf(out, size, "%s/%s/mime", home, fallback);
}

/*
 * one machine runs per user regardless of XDG overrides. keep the lock in the system-assigned per-user
 * temporary directory, outside environment-controlled paths.
 */
static void lock_path(char *out, size_t size)
{
#ifdef _CS_DARWIN_USER_TEMP_DIR
    char dir[MIME_PATH_MAX];
    size_t len = confstr(_CS_DARWIN_USER_TEMP_DIR, dir, sizeof(dir));
    if (len > 0 && len <= sizeof(dir)) {
        len = strlen(dir);
        while (len > 1 && dir[len - 1] == '/')
            len--;
        snprintf(out, size, "%.*s/mime.lock", (int)len, dir);
        return;
    }
#endif
    snprintf(out, size, "/tmp/mime-%u.lock", (unsigned)getuid());
}

bool mime_paths_init(MimePaths *paths)
{
    memset(paths, 0, sizeof(*paths));
    xdg_dir(paths->config, sizeof(paths->config), "XDG_CONFIG_HOME", ".config");
    xdg_dir(paths->data, sizeof(paths->data), "XDG_DATA_HOME", ".local/share");
    xdg_dir(paths->state, sizeof(paths->state), "XDG_STATE_HOME", ".local/state");
    xdg_dir(paths->cache, sizeof(paths->cache), "XDG_CACHE_HOME", ".cache");

    /*
     * XDG requires runtime directory semantics when XDG_RUNTIME_DIR is unset. macOS TMPDIR is private to the
     * user and cleared on reboot, so it qualifies.
     */
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime && runtime[0] == '/') {
        size_t len = strlen(runtime);
        while (len > 1 && runtime[len - 1] == '/')
            len--;
        snprintf(paths->runtime, sizeof(paths->runtime), "%.*s/mime", (int)len, runtime);
    } else {
        const char *tmp = getenv("TMPDIR");
        if (!tmp || tmp[0] != '/')
            tmp = "/tmp";
        size_t len = strlen(tmp);
        while (len > 1 && tmp[len - 1] == '/')
            len--;
        snprintf(paths->runtime, sizeof(paths->runtime), "%.*s/mime-%u", (int)len, tmp, (unsigned)getuid());
    }

    snprintf(paths->drive_c, sizeof(paths->drive_c), "%s/drive_c", paths->data);
    snprintf(paths->socket, sizeof(paths->socket), "%s/mime.sock", paths->runtime);
    snprintf(paths->pidfile, sizeof(paths->pidfile), "%s/mime.pid", paths->runtime);
    lock_path(paths->lockfile, sizeof(paths->lockfile));
    snprintf(paths->logfile, sizeof(paths->logfile), "%s/vmm.log", paths->state);

#ifdef __APPLE__
    char exe[MIME_PATH_MAX];
    uint32_t exe_size = sizeof(exe);
    if (_NSGetExecutablePath(exe, &exe_size) != 0) {
        mime_error("executable path too long");
        return false;
    }
#else
    const char *exe = "/proc/self/exe";
#endif
    char *resolved = realpath(exe, nullptr);
    if (!resolved) {
        mime_error("cannot resolve executable path: %s", strerror(errno));
        return false;
    }
    char *slash = strrchr(resolved, '/');
    if (slash)
        *slash = 0;
    size_t dir_len = mime_strlcpy(paths->exe_dir, resolved, sizeof(paths->exe_dir));
    free(resolved);
    if (dir_len >= sizeof(paths->exe_dir)) {
        mime_error("executable directory too long");
        return false;
    }

    if (strlen(paths->socket) >= 100) {
        mime_error("socket path too long: %s", paths->socket);
        return false;
    }
    return true;
}

bool mime_paths_ensure(const MimePaths *paths)
{
    const char *dirs[] = {paths->config, paths->data, paths->state, paths->cache};
    for (size_t i = 0; i < MIME_ARRAY_COUNT(dirs); i++) {
        if (!mime_mkdir_p(dirs[i], 0755)) {
            mime_error("cannot create %s: %s", dirs[i], strerror(errno));
            return false;
        }
    }
    if (!mime_mkdir_p(paths->runtime, 0700)) {
        mime_error("cannot create %s: %s", paths->runtime, strerror(errno));
        return false;
    }
    return true;
}

/* Only whole directory prefixes match; a sibling named drive_c-other is not on C:. */
static const char *relative_to_root(const char *path, const char *root)
{
    size_t length = strlen(root);
    return length && strncmp(path, root, length) == 0 && (path[length] == '/' || path[length] == 0)
               ? path + length
               : nullptr;
}

void mime_paths_to_guest(const MimePaths *paths, const char *host, char *out, size_t size)
{
    const char *rest = relative_to_root(host, paths->drive_c);
    if (!rest) {
        /* Launchers resolve host paths before mapping them. A relocated/symlinked C: must keep its drive identity. */
        char *resolved = realpath(paths->drive_c, nullptr);
        if (resolved) {
            rest = relative_to_root(host, resolved);
            free(resolved);
        }
    }
    char drive;
    if (rest) {
        drive = 'C';
    } else {
        drive = 'Z';
        rest = host;
        MimeHostDrive *drives = mime_xcalloc(MIME_FS_MAX_DRIVES, sizeof(*drives));
        size_t count = mime_drives_scan(paths, false, drives, MIME_FS_MAX_DRIVES), best = 0;
        for (size_t i = 0; i < count; i++) {
            size_t n = strlen(drives[i].root);
            if (n > best && !strncmp(host, drives[i].root, n) && (host[n] == '/' || !host[n])) {
                best = n;
                drive = drives[i].letter;
                rest = host + n;
            }
        }
        free(drives);
    }
    size_t n = (size_t)snprintf(out, size, "%c:", drive);
    if (!*rest)
        rest = "/";
    for (const char *p = rest; *p && n + 1 < size; p++)
        out[n++] = *p == '/' ? '\\' : *p;
    out[n] = 0;
}

bool mime_paths_to_host(const MimePaths *paths, const char *guest, char *out, size_t size)
{
    char root[MIME_PATH_MAX];
    if (!guest[0] || guest[1] != ':' || !mime_paths_drive_root(paths, guest[0], root, sizeof(root)))
        return false;
    /* resolves dot components after the drive while keeping the path below its root. */
    char copy[MIME_PATH_MAX * 2];
    mime_strlcpy(copy, guest + 2, sizeof(copy));
    char *components[256];
    int depth = 0;
    char *save = nullptr;
    for (char *p = copy; *p; p++)
        if (*p == '\\')
            *p = '/';
    for (char *c = strtok_r(copy, "/", &save); c; c = strtok_r(nullptr, "/", &save)) {
        if (!strcmp(c, ".") || !*c)
            continue;
        if (!strcmp(c, "..")) {
            if (depth)
                depth--;
            continue;
        }
        if (depth == 256)
            return false;
        components[depth++] = c;
    }
    size_t n = (size_t)snprintf(out, size, "%s", root);
    if (n >= size)
        return false;
    for (int i = 0; i < depth; i++) {
        int w = snprintf(out + n, size - n, "/%s", components[i]);
        if (w < 0 || (size_t)w >= size - n)
            return false;
        n += (size_t)w;
    }
    if (!depth && n + 2 <= size) {
        out[n++] = '/';
        out[n] = 0;
    }
    return n < size;
}
