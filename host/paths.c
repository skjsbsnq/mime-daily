#include "mime_host.h"

#include <mime/abi.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *relative_to_root(const char *path, const char *root);

typedef struct XdgSpec {
    const char *key;
    const char *win_name;
} XdgSpec;

static const XdgSpec g_xdg_specs[MIME_XDG_DIR_COUNT] = {
    {"XDG_DESKTOP_DIR", "Desktop"},   {"XDG_DOCUMENTS_DIR", "Documents"},
    {"XDG_DOWNLOAD_DIR", "Downloads"}, {"XDG_MUSIC_DIR", "Music"},
    {"XDG_PICTURES_DIR", "Pictures"}, {"XDG_VIDEOS_DIR", "Videos"},
};

const char *mime_xdg_win_name(size_t index)
{
    return index < MIME_XDG_DIR_COUNT ? g_xdg_specs[index].win_name : nullptr;
}

/* names windows keeps in a user profile that are not host home entries. */
bool mime_paths_is_win_private(const char *name)
{
    static const char *const entries[] = {
        "AppData",        "NTUSER.DAT",   "ntuser.ini",  "ntuser.pol", "Application Data", "Local Settings",
        "Cookies",        "NetHood",      "PrintHood",   "Recent",     "SendTo",           "Start Menu",
        "Templates",      "My Documents", "My Music",    "My Pictures", "My Videos",       "IntelGraphicsProfiles",
        "Searches",       "Contacts",     "Favorites",   "Links",      "Saved Games",
    };
    if (!name || !name[0])
        return false;
    if (!strncasecmp(name, "ntuser.dat", 10) && (name[10] == '.' || name[10] == '{' || name[10] == '\0'))
        return true;
    for (size_t i = 0; i < MIME_ARRAY_COUNT(entries); i++)
        if (!strcasecmp(name, entries[i]))
            return true;
    return false;
}

static void strip_trailing_slashes(char *path)
{
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/')
        path[--len] = 0;
}

static void canonicalize_or_copy(const char *src, char *out, size_t size)
{
    char resolved[PATH_MAX];
    if (realpath(src, resolved)) {
        mime_strlcpy(out, resolved, size);
    } else {
        mime_strlcpy(out, src, size);
    }
    strip_trailing_slashes(out);
}

static void resolve_home(char *out, size_t size)
{
    const char *home = getenv("HOME");
    if (!home || home[0] != '/') {
        const struct passwd *pw = getpwuid(getuid());
        home = pw ? pw->pw_dir : nullptr;
    }
    if (!home || home[0] != '/') {
        out[0] = 0;
        return;
    }
    canonicalize_or_copy(home, out, size);
}

/* a value of user-dirs.dirs: quoted with backslash escapes, or bare, expanding $HOME only. */
static bool parse_xdg_value(const char *val, const char *home, char *out, size_t size)
{
    char unescaped[MIME_PATH_MAX];
    size_t n = 0;
    if (*val == '"') {
        val++;
        while (*val && *val != '"' && *val != '\n' && *val != '\r') {
            if (*val == '\\' && val[1])
                val++;
            if (n + 1 >= sizeof(unescaped))
                return false;
            unescaped[n++] = *val++;
        }
    } else {
        while (*val && *val != '\n' && *val != '\r' && *val != ' ' && *val != '\t') {
            if (n + 1 >= sizeof(unescaped))
                return false;
            unescaped[n++] = *val++;
        }
    }
    unescaped[n] = 0;
    if (!n)
        return false;
    char expanded[MIME_PATH_MAX];
    if (!strcmp(unescaped, "$HOME")) {
        mime_strlcpy(expanded, home, sizeof(expanded));
    } else if (!strncmp(unescaped, "$HOME/", 6)) {
        snprintf(expanded, sizeof(expanded), "%s/%s", home, unescaped + 6);
    } else if (unescaped[0] == '/') {
        mime_strlcpy(expanded, unescaped, sizeof(expanded));
    } else {
        return false;
    }
    canonicalize_or_copy(expanded, out, size);
    return out[0] == '/';
}

static void load_xdg_user_dirs(MimePaths *paths)
{
    if (!paths->home[0])
        return;
    for (size_t i = 0; i < MIME_XDG_DIR_COUNT; i++) {
        char def[MIME_PATH_MAX];
        snprintf(def, sizeof(def), "%s/%s", paths->home, g_xdg_specs[i].win_name);
        canonicalize_or_copy(def, paths->xdg_dirs[i], sizeof(paths->xdg_dirs[i]));
        if (!strcmp(paths->xdg_dirs[i], paths->home) || !strcmp(paths->xdg_dirs[i], "/"))
            mime_strlcpy(paths->xdg_dirs[i], def, sizeof(paths->xdg_dirs[i]));
    }
    char cfg[MIME_PATH_MAX];
    const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
    if (xdg_cfg && xdg_cfg[0] == '/')
        snprintf(cfg, sizeof(cfg), "%s/user-dirs.dirs", xdg_cfg);
    else
        snprintf(cfg, sizeof(cfg), "%s/.config/user-dirs.dirs", paths->home);
    char *text = mime_read_file(cfg, nullptr);
    if (!text)
        return;
    char *save = nullptr;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
        while (*line == ' ' || *line == '\t')
            line++;
        if (!*line || *line == '#')
            continue;
        for (size_t i = 0; i < MIME_XDG_DIR_COUNT; i++) {
            size_t klen = strlen(g_xdg_specs[i].key);
            if (strncmp(line, g_xdg_specs[i].key, klen) != 0 || line[klen] != '=')
                continue;
            char dir[MIME_PATH_MAX];
            if (!parse_xdg_value(line + klen + 1, paths->home, dir, sizeof(dir)))
                break;
            if (!strcmp(dir, paths->home) || !strcmp(dir, "/") || relative_to_root(dir, paths->drive_c))
                break;
            mime_strlcpy(paths->xdg_dirs[i], dir, sizeof(paths->xdg_dirs[i]));
            break;
        }
    }
    free(text);
}

bool mime_paths_user_name(const MimePaths *paths, char *out, size_t size)
{
    if (!size)
        return false;
    out[0] = 0;
    char ini[MIME_PATH_MAX];
    snprintf(ini, sizeof(ini), "%s/machine.ini", paths->data);
    char *text = mime_read_file(ini, nullptr);
    if (text) {
        char *save = nullptr;
        for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
            const char *val = nullptr;
            if (!strncmp(line, "user=", 5))
                val = line + 5;
            else if (!strncmp(line, "user_name=", 10))
                val = line + 10;
            if (!val)
                continue;
            char value[MIME_PATH_MAX];
            mime_strlcpy(value, val, sizeof(value));
            value[strcspn(value, "\r\n")] = 0;
            if (value[0]) {
                mime_strlcpy(out, value, size);
                free(text);
                return true;
            }
        }
        free(text);
    }
    const struct passwd *pw = getpwuid(getuid());
    const char *fallback = pw && pw->pw_name && pw->pw_name[0] ? pw->pw_name : getenv("USER");
    if (!fallback || !fallback[0])
        fallback = "User";
    mime_strlcpy(out, fallback, size);
    return out[0] != 0;
}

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
    resolve_home(paths->home, sizeof(paths->home));
    load_xdg_user_dirs(paths);
    snprintf(paths->socket, sizeof(paths->socket), "%s/mime.sock", paths->runtime);
    snprintf(paths->pidfile, sizeof(paths->pidfile), "%s/mime.pid", paths->runtime);
    lock_path(paths->lockfile, sizeof(paths->lockfile));
    snprintf(paths->logfile, sizeof(paths->logfile), "%s/vmm.log", paths->state);

    char exe[MIME_PATH_MAX];
    char resolved[MIME_PATH_MAX];
#ifdef __APPLE__
    uint32_t exe_size = sizeof(exe);
    bool found = _NSGetExecutablePath(exe, &exe_size) == 0;
#else
    mime_strlcpy(exe, "/proc/self/exe", sizeof(exe));
    bool found = true;
#endif
    if (found && realpath(exe, resolved)) {
        char *slash = strrchr(resolved, '/');
        if (slash)
            *slash = 0;
        mime_strlcpy(paths->exe_dir, resolved, sizeof(paths->exe_dir));
    } else {
        mime_strlcpy(paths->exe_dir, ".", sizeof(paths->exe_dir));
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

static bool append_guest_tail(char *out, size_t size, const char *prefix, const char *rest, bool need_slash)
{
    size_t n = (size_t)snprintf(out, size, "%s", prefix);
    if (n >= size)
        return false;
    if (!*rest && need_slash)
        rest = "/";
    for (const char *p = rest; *p; p++) {
        if (n + 1 >= size)
            return false;
        out[n++] = *p == '/' ? '\\' : *p;
    }
    out[n] = 0;
    return true;
}

static bool find_home_entry(const char *home, const char *name, char *matched, size_t size)
{
    char full[MIME_PATH_MAX];
    snprintf(full, sizeof(full), "%s/%s", home, name);
    struct stat st;
    if (lstat(full, &st) == 0) {
        mime_strlcpy(matched, name, size);
        return true;
    }
    DIR *d = opendir(home);
    if (!d)
        return false;
    bool found = false;
    for (struct dirent *e; !found && (e = readdir(d));) {
        if (!strcasecmp(e->d_name, name)) {
            mime_strlcpy(matched, e->d_name, size);
            found = true;
        }
    }
    closedir(d);
    return found;
}

bool mime_paths_to_guest(const MimePaths *paths, const char *host, char *out, size_t size)
{
    if (size)
        out[0] = 0;
    if (!host || host[0] != '/')
        return false;
    const char *rest = relative_to_root(host, paths->drive_c);
    if (!rest) {
        /* Launchers resolve host paths before mapping them. A relocated/symlinked C: must keep its drive identity. */
        char *resolved = realpath(paths->drive_c, nullptr);
        if (resolved) {
            rest = relative_to_root(host, resolved);
            free(resolved);
        }
    }
    if (rest)
        return append_guest_tail(out, size, "C:", rest, true);

    char drive = 0;
    MimeHostDrive *drives = mime_xcalloc(MIME_FS_MAX_DRIVES, sizeof(*drives));
    size_t count = mime_drives_scan(paths, false, drives, MIME_FS_MAX_DRIVES), best = 0;
    for (size_t i = 0; i < count; i++) {
        const char *sub = relative_to_root(host, drives[i].root);
        size_t n = strlen(drives[i].root);
        if (sub && n > best) {
            best = n;
            drive = drives[i].letter;
            rest = sub;
        }
    }
    free(drives);
    if (drive) {
        char prefix[4];
        snprintf(prefix, sizeof(prefix), "%c:", drive);
        return append_guest_tail(out, size, prefix, rest, true);
    }

    if (paths->home[0]) {
        char user[64];
        if (mime_paths_user_name(paths, user, sizeof(user))) {
            size_t xdg_best = 0;
            size_t xdg_idx = MIME_XDG_DIR_COUNT;
            const char *xdg_rest = nullptr;
            for (size_t i = 0; i < MIME_XDG_DIR_COUNT; i++) {
                if (!paths->xdg_dirs[i][0])
                    continue;
                const char *sub = relative_to_root(host, paths->xdg_dirs[i]);
                size_t n = strlen(paths->xdg_dirs[i]);
                if (sub && n > xdg_best) {
                    xdg_best = n;
                    xdg_idx = i;
                    xdg_rest = sub;
                }
            }
            if (xdg_idx < MIME_XDG_DIR_COUNT) {
                char prefix[MIME_PATH_MAX];
                snprintf(prefix, sizeof(prefix), "C:\\Users\\%s\\%s", user, g_xdg_specs[xdg_idx].win_name);
                return append_guest_tail(out, size, prefix, xdg_rest, false);
            }
            rest = relative_to_root(host, paths->home);
            if (!rest) {
                const char *raw_home = getenv("HOME");
                if (raw_home && raw_home[0] == '/')
                    rest = relative_to_root(host, raw_home);
            }
            if (rest) {
                if (rest[0] == '/') {
                    const char *p = rest + 1;
                    size_t flen = strcspn(p, "/");
                    char first[256];
                    if (flen && flen < sizeof(first)) {
                        memcpy(first, p, flen);
                        first[flen] = 0;
                        if (mime_paths_is_win_private(first))
                            return false;
                        /*
                         * A literal home entry named like a windows profile directory (for example ~/Documents)
                         * would be echoed back by the guest as the XDG directory (~/文档). Keep such a host path
                         * on Z: so a launcher path under it still opens the very same host file.
                         */
                        for (size_t i = 0; i < MIME_XDG_DIR_COUNT; i++) {
                            if (strcasecmp(first, g_xdg_specs[i].win_name) != 0 || !paths->xdg_dirs[i][0])
                                continue;
                            char literal[MIME_PATH_MAX];
                            snprintf(literal, sizeof(literal), "%s/%s", paths->home, first);
                            if (strcmp(literal, paths->xdg_dirs[i]) != 0 && mime_dir_exists(paths->xdg_dirs[i])) {
                                struct stat st;
                                if (lstat(literal, &st) == 0)
                                    return append_guest_tail(out, size, "Z:", host, false);
                            }
                        }
                    }
                }
                char prefix[MIME_PATH_MAX];
                snprintf(prefix, sizeof(prefix), "C:\\Users\\%s", user);
                return append_guest_tail(out, size, prefix, rest, false);
            }
        }
    }

    /* local convention: host paths outside the drives and the home directory stay on Z:. */
    return append_guest_tail(out, size, "Z:", host, false);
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
    int start = 0;
    char matched_home[256];
    char letter = (char)toupper((unsigned char)guest[0]);
    if (letter == 'C' && depth >= 2 && !strcasecmp(components[0], "Users") && paths->home[0]) {
        char user[64];
        if (mime_paths_user_name(paths, user, sizeof(user)) && !strcasecmp(components[1], user)) {
            if (depth == 2) {
                mime_strlcpy(root, paths->home, sizeof(root));
                start = 2;
            } else if (!mime_paths_is_win_private(components[2])) {
                bool xdg_hit = false;
                for (size_t i = 0; i < MIME_XDG_DIR_COUNT; i++) {
                    if (!strcasecmp(components[2], g_xdg_specs[i].win_name) && paths->xdg_dirs[i][0] &&
                        mime_dir_exists(paths->xdg_dirs[i])) {
                        mime_strlcpy(root, paths->xdg_dirs[i], sizeof(root));
                        start = 3;
                        xdg_hit = true;
                        break;
                    }
                }
                if (!xdg_hit && find_home_entry(paths->home, components[2], matched_home, sizeof(matched_home))) {
                    mime_strlcpy(root, paths->home, sizeof(root));
                    components[2] = matched_home;
                    start = 2;
                }
            }
        }
    }
    size_t n = (size_t)snprintf(out, size, "%s", root);
    if (n >= size)
        return false;
    for (int i = start; i < depth; i++) {
        int w = snprintf(out + n, size - n, "/%s", components[i]);
        if (w < 0 || (size_t)w >= size - n)
            return false;
        n += (size_t)w;
    }
    if (start == depth && n + 2 <= size) {
        out[n++] = '/';
        out[n] = 0;
    }
    return n < size;
}
