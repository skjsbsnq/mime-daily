/*
 * exports guest Start Menu and desktop shortcuts to host application entries. entries run programs through Mime run,
 * use shortcut icons, group Windows by AppUserModelID and expose jump-list tasks as actions. enable with shortcuts =
 * true in config.ini's [desktop] section or MIME_DESKTOP_SHORTCUTS=1. MIME_DESKTOP_DATA overrides the desktop data
 * directory. inotify watches guest shortcut folders; startup rebuilds entries, and only entries marked
 * X-Mime-Managed are changed or removed.
 */
#include "ui_internal.h"
#include "desktop_file.h"

#include "../icon.h"
#include "../instance.h"
#include "../mime_cli.h"
#include "../identity.h"
#include "../lnk.h"
#include "../rom.h"
#include "../ui/pe_icon.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_WATCHES 512
#define MAX_SOURCES 8
#define MAX_DEPTH 4
#define SETTLE_MS 150
#define MAX_PENDING 128

typedef struct Task {
    char title[128];
    char exec[2400];
} Task;

typedef struct TaskList {
    struct TaskList *next;
    char aumid[160];
    uint32_t count;
    Task tasks[MIME_JUMPLIST_TASKS];
} TaskList;

typedef struct Entry {
    struct Entry *next;
    char id[200];
    bool published;
    char desktop_file[MIME_PATH_MAX];
    char icon_file[MIME_PATH_MAX];
    char sources[MAX_SOURCES][MIME_PATH_MAX];
    int source_count;
    char aumid[160];
    char name[160];
    char comment[260];
    char exec[6000];
    char path[MIME_PATH_MAX];
    char window_class[200];
    char program[MIME_PATH_MAX]; /* the host path of the program, and its arguments as the shortcut has them. */
    char arguments[2048];
    char schemes[2700]; /* the url protocols the program answers in the guest, with commas between. */
} Entry;

typedef struct Watch {
    int wd;
    char path[MIME_PATH_MAX];
    int depth;
} Watch;

typedef struct Pending {
    char path[MIME_PATH_MAX];
    uint64_t due;
    int tries;
} Pending;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static const MimePaths *g_paths;
static char g_user[32];
static char g_data[MIME_PATH_MAX];  /* the data directory of the desktop. */
static char g_exe[MIME_PATH_MAX];   /* the mime that starts the programs. */
static int g_inotify = -1;
static Watch g_watches[MAX_WATCHES];
static int g_watch_count;
static Pending g_pending[MAX_PENDING];
static int g_pending_count;
static Entry *g_entries;
static TaskList *g_tasks;
static bool g_running;

/* ------------------------------------------------------------------ the setting */

static bool parse_bool(const char *text)
{
    return !strcasecmp(text, "true") || !strcasecmp(text, "yes") || !strcasecmp(text, "on") || !strcmp(text, "1");
}

static bool config_value(const char *path, const char *section, const char *key, char *out, size_t size)
{
    size_t length;
    char *text = mime_read_file(path, &length);
    if (!text)
        return false;
    char *copy = mime_xmalloc(length + 1);
    memcpy(copy, text, length);
    copy[length] = 0;
    free(text);
    bool found = false, in_section = false;
    char *save = nullptr;
    for (char *line = strtok_r(copy, "\r\n", &save); line && !found; line = strtok_r(nullptr, "\r\n", &save)) {
        while (isspace((unsigned char)*line))
            line++;
        if (*line == '#' || *line == ';' || !*line)
            continue;
        if (*line == '[') {
            char *end = strchr(line, ']');
            in_section = end && (size_t)(end - line - 1) == strlen(section) && !strncasecmp(line + 1, section, strlen(section));
            continue;
        }
        char *eq = strchr(line, '=');
        if (!in_section || !eq)
            continue;
        char *name_end = eq;
        while (name_end > line && isspace((unsigned char)name_end[-1]))
            name_end--;
        if ((size_t)(name_end - line) != strlen(key) || strncasecmp(line, key, strlen(key)))
            continue;
        char *value = eq + 1;
        while (isspace((unsigned char)*value))
            value++;
        char *end = value + strlen(value);
        while (end > value && isspace((unsigned char)end[-1]))
            end--;
        *end = 0;
        mime_strlcpy(out, value, size);
        found = true;
    }
    free(copy);
    return found;
}

bool mime_desktop_setting(const MimePaths *paths, const char *key, const char *variable, bool fallback)
{
    const char *env = getenv(variable);
    if (env && *env)
        return parse_bool(env);
    char path[MIME_PATH_MAX], value[32];
    mime_path_join(path, sizeof(path), paths->config, "config.ini");
    return config_value(path, "desktop", key, value, sizeof(value)) ? parse_bool(value) : fallback;
}

static bool setting_enabled(const MimePaths *paths)
{
    return mime_desktop_setting(paths, "shortcuts", "MIME_DESKTOP_SHORTCUTS", false);
}

void mime_desktop_data(char *out, size_t size)
{
    const char *env = getenv("MIME_DESKTOP_DATA");
    if (!env || env[0] != '/')
        env = getenv("XDG_DATA_HOME");
    if (env && env[0] == '/') {
        mime_strlcpy(out, env, size);
        return;
    }
    const char *home = getenv("HOME");
    snprintf(out, size, "%s/.local/share", home && *home ? home : "");
}

/* ------------------------------------------------------------------ paths of the guest */

static bool env_value(const char *name, char *out, size_t size)
{
    static const struct {
        const char *name;
        const char *value; /* the user's name is %U. */
    } table[] = {{"USERPROFILE", "C:\\Users\\%U"},
                 {"HOMEPATH", "\\Users\\%U"},
                 {"HOMEDRIVE", "C:"},
                 {"APPDATA", "C:\\Users\\%U\\AppData\\Roaming"},
                 {"LOCALAPPDATA", "C:\\Users\\%U\\AppData\\Local"},
                 {"TEMP", "C:\\Users\\%U\\AppData\\Local\\Temp"},
                 {"TMP", "C:\\Users\\%U\\AppData\\Local\\Temp"},
                 {"PROGRAMDATA", "C:\\ProgramData"},
                 {"ALLUSERSPROFILE", "C:\\ProgramData"},
                 {"PUBLIC", "C:\\Users\\Public"},
                 {"SYSTEMROOT", "C:\\Windows"},
                 {"WINDIR", "C:\\Windows"},
                 {"SYSTEMDRIVE", "C:"},
                 {"PROGRAMFILES", "C:\\Program Files"},
                 {"PROGRAMFILES(X86)", "C:\\Program Files (x86)"},
                 {"PROGRAMW6432", "C:\\Program Files"},
                 {"COMMONPROGRAMFILES", "C:\\Program Files\\Common Files"}};
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (strcasecmp(name, table[i].name))
            continue;
        size_t n = 0;
        for (const char *p = table[i].value; *p && n + 1 < size; p++) {
            if (p[0] == '%' && p[1] == 'U') {
                n += (size_t)snprintf(out + n, size - n, "%s", g_user);
                p++;
            } else {
                out[n++] = *p;
            }
        }
        out[n < size ? n : size - 1] = 0;
        return true;
    }
    return false;
}

/* expands guest environment variables in a path. */
static void expand(const char *in, char *out, size_t size)
{
    size_t n = 0;
    for (const char *p = in; *p && n + 1 < size;) {
        if (*p == '%') {
            const char *end = strchr(p + 1, '%');
            if (end && end - p - 1 < 40) {
                char name[48], value[MIME_PATH_MAX];
                memcpy(name, p + 1, (size_t)(end - p - 1));
                name[end - p - 1] = 0;
                if (env_value(name, value, sizeof(value))) {
                    n += (size_t)snprintf(out + n, size - n, "%s", value);
                    if (n >= size)
                        n = size - 1;
                    p = end + 1;
                    continue;
                }
            }
        }
        out[n++] = *p++;
    }
    out[n] = 0;
}

/* resolves guest paths case-insensitively on the host filesystem. */
static bool resolve_guest_path(const char *guest, char *host, size_t size)
{
    char current[MIME_PATH_MAX];
    if (!guest[0] || guest[1] != ':' || !mime_paths_drive_root(g_paths, guest[0], current, sizeof(current)))
        return false;
    char copy[MIME_PATH_MAX * 2];
    mime_strlcpy(copy, guest + 2, sizeof(copy));
    char *save = nullptr;
    for (char *p = copy; *p; p++)
        if (*p == '\\')
            *p = '/';
    for (char *component = strtok_r(copy, "/", &save); component; component = strtok_r(nullptr, "/", &save)) {
        if (!*component || !strcmp(component, ".") || !strcmp(component, ".."))
            return false;
        char next[MIME_PATH_MAX * 2];
        snprintf(next, sizeof(next), "%s/%s", current, component);
        struct stat st;
        if (stat(next, &st) != 0) {
            DIR *dir = opendir(current[0] ? current : "/");
            bool found = false;
            for (struct dirent *e; dir && (e = readdir(dir));)
                if (!strcasecmp(e->d_name, component)) {
                    snprintf(next, sizeof(next), "%s/%s", current, e->d_name);
                    found = true;
                    break;
                }
            if (dir)
                closedir(dir);
            if (!found)
                return false;
        }
        if (strlen(next) >= MIME_PATH_MAX)
            return false;
        mime_strlcpy(current, next, sizeof(current));
    }
    mime_strlcpy(host, current[0] ? current : "/", size);
    return true;
}

/* ------------------------------------------------------------------ text of an entry */

/* restricts filenames to letters, digits, dots, dashes and underscores. */
static void slug(char *out, size_t size, const char *in)
{
    size_t n = 0;
    for (const char *p = in; *p && n + 1 < size; p++)
        out[n++] = isalnum((unsigned char)*p) || *p == '.' || *p == '_' || *p == '-' ? *p : '-';
    out[n] = 0;
}

static uint32_t fnv(const char *text)
{
    uint32_t h = 2166136261u;
    for (; *text; text++)
        h = (h ^ (uint8_t)*text) * 16777619u;
    return h;
}

/* quotes and escapes Exec arguments according to the desktop entry specification. */
void mime_desktop_argument(char *out, size_t size, const char *arg)
{
    size_t n = strlen(out);
    bool quote = !*arg;
    for (const char *p = arg; *p; p++)
        if (strchr(" \t\n\"'\\><~|&;$*?#()`%", *p))
            quote = true;
    if (n + 1 < size && n)
        out[n++] = ' ';
    if (quote && n + 1 < size)
        out[n++] = '"';
    for (const char *p = arg; *p && n + 8 < size; p++) {
        if (*p == '%') {
            out[n++] = '%';
        } else if (quote && strchr("\"`$\\", *p)) {
            out[n++] = '\\';
        }
        out[n++] = *p;
    }
    if (quote && n + 1 < size)
        out[n++] = '"';
    out[n] = 0;
}

/* the arguments of a command line of Windows, as CommandLineToArgvW splits them. */
static int split_command_line(const char *line, char argv[][512], int max)
{
    int argc = 0;
    const char *p = line;
    while (argc < max) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        char *out = argv[argc];
        size_t n = 0;
        bool quoted = false;
        while (*p && (quoted || (*p != ' ' && *p != '\t'))) {
            size_t slashes = 0;
            while (*p == '\\') {
                slashes++;
                p++;
            }
            if (*p == '"') {
                for (size_t i = 0; i < slashes / 2 && n < 510; i++)
                    out[n++] = '\\';
                if (slashes % 2) {
                    if (n < 510)
                        out[n++] = '"';
                } else if (quoted && p[1] == '"') {
                    if (n < 510)
                        out[n++] = '"';
                    p++;
                } else {
                    quoted = !quoted;
                }
                p++;
            } else {
                for (size_t i = 0; i < slashes && n < 510; i++)
                    out[n++] = '\\';
                if (*p && n < 510)
                    out[n++] = *p++;
                else if (*p)
                    p++;
            }
        }
        out[n] = 0;
        argc++;
    }
    return argc;
}

/* with schemes, the desktop adds the address it opens as the last argument, and mime run takes it for itself. */
static void make_exec(char *out, size_t size, const char *program_host, const char *arguments, const char *schemes)
{
    out[0] = 0;
    mime_desktop_argument(out, size, g_exe);
    mime_desktop_argument(out, size, "run");
    if (schemes && schemes[0]) {
        mime_desktop_argument(out, size, "--protocols");
        mime_desktop_argument(out, size, schemes);
    }
    mime_desktop_argument(out, size, program_host);
    char (*argv)[512] = mime_xmalloc(32 * 512);
    int argc = split_command_line(arguments, argv, 32);
    for (int i = 0; i < argc; i++)
        mime_desktop_argument(out, size, argv[i]);
    free(argv);
    size_t n = strlen(out);
    if (schemes && schemes[0] && n + 4 < size)
        memcpy(out + n, " %u", 4);
}

/* ------------------------------------------------------------------ the entries */

static Entry *find_entry(const char *id)
{
    for (Entry *e = g_entries; e; e = e->next)
        if (!strcmp(e->id, id))
            return e;
    return nullptr;
}

static TaskList *find_tasks(const char *aumid)
{
    for (TaskList *t = g_tasks; t; t = t->next)
        if (!strcmp(t->aumid, aumid))
            return t;
    return nullptr;
}

static void applications_directory(char *out, size_t size)
{
    snprintf(out, size, "%s/applications", g_data);
}

/* Compatibility IDs use the same executable, actions and icon as the visible entry.
 * Only the canonical ID participates in menu enumeration and scheme registration. */
static int publish_entry(int dir, Entry *e, bool alias)
{
    char *text = nullptr;
    size_t length = 0;
    FILE *f = open_memstream(&text, &length);
    if (!f)
        return -1;
    fputs("[Desktop Entry]\nType=Application\nVersion=1.1\nName=", f);
    desktop_escape_value(f, e->name);
    if (e->comment[0]) {
        fputs("\nComment=", f);
        desktop_escape_value(f, e->comment);
    }
    fputs("\nExec=", f);
    desktop_escape_value(f, e->exec);
    if (e->path[0]) {
        fputs("\nPath=", f);
        desktop_escape_value(f, e->path);
    }
    if (e->icon_file[0]) {
        fputs("\nIcon=", f);
        desktop_escape_value(f, e->icon_file);
    }
    fputs("\nTerminal=false\nCategories=Utility;\n", f);
    if (!alias && e->schemes[0]) {
        fputs("MimeType=", f);
        for (const char *p = e->schemes; *p;) {
            const char *end = strchrnul(p, ',');
            fprintf(f, "x-scheme-handler/%.*s;", (int)(end - p), p);
            p = *end ? end + 1 : end;
        }
        fprintf(f, "\nX-Mime-Protocols=%s\n", e->schemes);
    }
    if (!alias && e->window_class[0]) {
        fputs("StartupWMClass=", f);
        desktop_escape_value(f, e->window_class);
        fputc('\n', f);
    }
    char marker[256], name[256];
    if (alias) {
        snprintf(name, sizeof(name), MIME_DESKTOP_NAMESPACE "%s.desktop", e->id);
        snprintf(marker, sizeof(marker), "\nX-Mime-AliasFor=%s.desktop\n", e->id);
        fprintf(f, "NoDisplay=true%s", marker);
    } else {
        snprintf(name, sizeof(name), "%s.desktop", e->id);
        mime_strlcpy(marker, MIME_MANAGED_MARK, sizeof(marker));
        fputs("X-Mime-Managed=true\n", f);
    }
    fputs("X-Mime-Shortcut=", f);
    desktop_escape_value(f, e->sources[0]);
    if (e->aumid[0]) {
        fputs("\nX-Mime-AppUserModelId=", f);
        desktop_escape_value(f, e->aumid);
    }
    fputc('\n', f);
    TaskList *tasks = e->aumid[0] ? find_tasks(e->aumid) : nullptr;
    if (tasks && tasks->count) {
        fputs("Actions=", f);
        for (uint32_t i = 0; i < tasks->count; i++)
            fprintf(f, "task%u;", i);
        fputc('\n', f);
        for (uint32_t i = 0; i < tasks->count; i++) {
            fprintf(f, "\n[Desktop Action task%u]\nName=", i);
            desktop_escape_value(f, tasks->tasks[i].title);
            fputs("\nExec=", f);
            desktop_escape_value(f, tasks->tasks[i].exec);
            fputc('\n', f);
        }
    }
    bool ok = !ferror(f);
    if (fclose(f) != 0)
        ok = false;
    int result = ok && text ? desktop_publish(dir, name, marker, text) : -1;
    free(text);
    return result;
}

static int write_entry(Entry *e)
{
    char path[MIME_PATH_MAX];
    applications_directory(path, sizeof(path));
    e->published = false;
    if (!mime_mkdir_p(path, 0755))
        return -1;
    int dir = desktop_directory(path);
    if (dir < 0)
        return -1;
    int result = publish_entry(dir, e, false);
    e->published = result >= 0;
    if (result >= 0 && publish_entry(dir, e, true) < 0)
        mime_warn("desktop: cannot publish compatibility ID for %s", e->id);
    close(dir);
    return result;
}

/* the protocols the entry had before the machine started: the guest names them again only when it opens a link. */
static void read_schemes(Entry *e)
{
    char path[MIME_PATH_MAX], name[256], *text = nullptr;
    applications_directory(path, sizeof(path));
    int dir = desktop_directory(path);
    if (dir < 0)
        return;
    snprintf(name, sizeof(name), "%s.desktop", e->id);
    desktop_existing(dir, name, MIME_MANAGED_MARK, &text);
    close(dir);
    char *line = text ? strstr(text, "\nX-Mime-Protocols=") : nullptr;
    if (line) {
        line += sizeof("\nX-Mime-Protocols=") - 1;
        size_t n = strcspn(line, "\n");
        bool plain = n > 0 && n < sizeof(e->schemes);
        for (size_t i = 0; i < n && plain; i++)
            plain = islower((unsigned char)line[i]) || isdigit((unsigned char)line[i]) || strchr("+-.,", line[i]);
        if (plain) {
            memcpy(e->schemes, line, n);
            e->schemes[n] = 0;
        }
    }
    free(text);
}

static void drop_entry(Entry *e)
{
    char path[MIME_PATH_MAX], name[256], marker[256];
    applications_directory(path, sizeof(path));
    int dir = desktop_directory(path);
    if (dir >= 0) {
        snprintf(name, sizeof(name), MIME_DESKTOP_NAMESPACE "%s.desktop", e->id);
        snprintf(marker, sizeof(marker), "\nX-Mime-AliasFor=%s.desktop\n", e->id);
        if (desktop_alias_owned(dir, name, name) && desktop_remove_alias(dir, name, marker) < 0)
            mime_warn("desktop: could not remove %s", name);
        snprintf(name, sizeof(name), "%s.desktop", e->id);
        if (desktop_existing(dir, name, MIME_MANAGED_MARK, nullptr) == 1 &&
            unlinkat(dir, name, 0) == 0 && e->icon_file[0])
            unlink(e->icon_file);
        close(dir);
    }
    for (Entry **link = &g_entries; *link; link = &(*link)->next)
        if (*link == e) {
            *link = e->next;
            break;
        }
    mime_info("desktop: removed %s", e->desktop_file);
    free(e);
}

static void remove_source(const char *lnk)
{
    for (Entry *e = g_entries; e;) {
        Entry *next = e->next;
        for (int i = 0; i < e->source_count; i++)
            if (!strcmp(e->sources[i], lnk)) {
                memmove(e->sources[i], e->sources[i + 1], (size_t)(e->source_count - i - 1) * sizeof(e->sources[0]));
                e->source_count--;
                break;
            }
        if (!e->source_count)
            drop_entry(e);
        e = next;
    }
}

/* chooses standard icon-theme sizes for a nonstandard source image. */
static uint32_t theme_size(uint32_t side)
{
    static const uint32_t sizes[] = {16, 22, 24, 32, 36, 48, 64, 72, 96, 128, 192, 256, 512};
    uint32_t best = sizes[0];
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
        if (side >= sizes[i])
            best = sizes[i];
    return best;
}

/* A generated icon belongs to a launcher only when that launcher names the exact path. */
static bool names_icon(const char *entry, const char *path)
{
    if (!entry)
        return false;
    char marker[MIME_PATH_MAX * 4 + 16];
    FILE *f = fmemopen(marker, sizeof(marker), "w");
    if (!f)
        return false;
    fputs("\nIcon=", f);
    desktop_escape_value(f, path);
    fputc('\n', f);
    bool ok = !ferror(f);
    return fclose(f) == 0 && ok && desktop_marker(entry, marker);
}

/* writes the shortcut's themed icon and returns its path, or nothing. */
static bool make_icon(const MimeLink *link, const char *program_host, const char *id, char *out, size_t size)
{
    char location[MIME_PATH_MAX], host[MIME_PATH_MAX];
    expand(link->icon_raw[0] ? link->icon_raw : link->icon, location, sizeof(location));
    bool from_program = !location[0];
    /* the system libraries are not files of the drive, an icon of imageres.dll comes from the embedded copy. */
    const MimeRomEntry *rom = !from_program && location[1] == ':' ? mime_rom_find(location + 2) : nullptr;
    if (from_program) {
        mime_strlcpy(host, program_host, sizeof(host));
    } else if (rom) {
        host[0] = 0;
    } else if (!resolve_guest_path(location, host, sizeof(host))) {
        mime_strlcpy(host, program_host, sizeof(host));
        from_program = true;
    }
    void *ico = nullptr;
    size_t ico_size = 0;
    size_t n = strlen(host);
    bool plain = n > 4 && !strcasecmp(host + n - 4, ".ico");
    if (plain) {
        ico = mime_read_file(host, &ico_size);
    } else if (rom) {
        const uint8_t *image = (const uint8_t *)mime_rom + rom->offset;
        int group = link->icon_index < 0 ? -link->icon_index : -1;
        if (!mime_pe_icon_extract(image, rom->size, group, &ico, &ico_size) && group >= 0)
            mime_pe_icon_extract(image, rom->size, -1, &ico, &ico_size);
    } else {
        int group = (!from_program && link->icon_index < 0) ? -link->icon_index : -1;
        if (!mime_pe_icon_read(host, group, &ico, &ico_size) && group >= 0)
            mime_pe_icon_read(host, -1, &ico, &ico_size);
    }
    if (!ico)
        return false;
    void *png = nullptr;
    size_t png_size = 0;
    uint32_t side = 0;
    bool ok = mime_ico_to_png(ico, ico_size, &png, &png_size, &side);
    free(ico);
    if (!ok)
        return false;
    uint32_t dir_size = theme_size(side);
    char dir[MIME_PATH_MAX + 64], name[256], appdir[MIME_PATH_MAX + 16], *entry = nullptr;
    snprintf(dir, sizeof(dir), "%s/icons/hicolor/%ux%u/apps", g_data, dir_size, dir_size);
    applications_directory(appdir, sizeof(appdir));
    int apps = mime_mkdir_p(appdir, 0755) ? desktop_directory(appdir) : -1;
    snprintf(name, sizeof(name), "%s.desktop", id);
    ok = apps >= 0 && desktop_existing(apps, name, MIME_MANAGED_MARK, &entry) >= 0;
    if (apps >= 0)
        close(apps);
    int fd = ok && mime_mkdir_p(dir, 0755) ? desktop_directory(dir) : -1;
    snprintf(name, sizeof(name), "%s.png", id);
    int length = snprintf(out, size, "%s/%s", dir, name);
    ok = fd >= 0 && length >= 0 && (size_t)length < size;
    if (ok) {
        struct stat st;
        bool exists = fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW) == 0;
        ok = exists ? S_ISREG(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 022) &&
                          names_icon(entry, out)
                    : errno == ENOENT;
        if (ok)
            ok = desktop_store(fd, name, png, png_size, exists ? &st : nullptr) >= 0;
    }
    if (!ok)
        out[0] = 0;
    if (fd >= 0)
        close(fd);
    free(entry);
    free(png);
    return ok;
}

static void process_link(const char *lnk_host)
{
    size_t size;
    void *data = mime_read_file(lnk_host, &size);
    MimeLink link;
    if (!data || !mime_lnk_parse(data, size, &link)) {
        free(data);
        remove_source(lnk_host);
        return;
    }
    free(data);
    /* the program: a file of the guest below the folders programs live in, never the system's own tools. */
    char target[MIME_PATH_MAX], program_host[MIME_PATH_MAX];
    expand(link.target_raw[0] ? link.target_raw : link.target, target, sizeof(target));
    bool eligible = resolve_guest_path(target, program_host, sizeof(program_host));
    if (!eligible && link.target[0] && strcmp(link.target, target))
        eligible = resolve_guest_path(link.target, program_host, sizeof(program_host));
    struct stat st;
    size_t tn = strlen(target);
    eligible = eligible && stat(program_host, &st) == 0 && S_ISREG(st.st_mode) && tn > 4 &&
               !strcasecmp(target + tn - 4, ".exe") && strncasecmp(target, "C:\\Windows\\", 11) != 0;
    if (!eligible) {
        remove_source(lnk_host);
        return;
    }
    char name[160];
    const char *base = strrchr(lnk_host, '/');
    mime_strlcpy(name, base ? base + 1 : lnk_host, sizeof(name));
    size_t nn = strlen(name);
    if (nn > 4 && !strcasecmp(name + nn - 4, ".lnk"))
        name[nn - 4] = 0;

    char id[200], key[2300];
    if (link.aumid[0]) {
        char s[170];
        slug(s, sizeof(s), link.aumid);
        snprintf(id, sizeof(id), "mime.%s", s);
    } else {
        char s[80];
        slug(s, sizeof(s), name);
        snprintf(key, sizeof(key), "%s|%s", program_host, link.arguments);
        snprintf(id, sizeof(id), "mime-%s-%08x", s, fnv(key));
    }
    /* removes the previous entry when a shortcut changes identity. */
    for (Entry *e = g_entries; e;) {
        Entry *next = e->next;
        if (strcmp(e->id, id))
            for (int i = 0; i < e->source_count; i++)
                if (!strcmp(e->sources[i], lnk_host)) {
                    memmove(e->sources[i], e->sources[i + 1], (size_t)(e->source_count - i - 1) * sizeof(e->sources[0]));
                    e->source_count--;
                    if (!e->source_count)
                        drop_entry(e);
                    break;
                }
        e = next;
    }
    Entry *e = find_entry(id);
    bool created = !e;
    if (!e) {
        e = mime_xcalloc(1, sizeof(*e));
        mime_strlcpy(e->id, id, sizeof(e->id));
        char dir[MIME_PATH_MAX];
        applications_directory(dir, sizeof(dir));
        snprintf(e->desktop_file, sizeof(e->desktop_file), "%s/%s.desktop", dir, id);
        e->next = g_entries;
        g_entries = e;
        if (mime_desktop_setting(g_paths, "protocols", "MIME_DESKTOP_PROTOCOLS", true))
            read_schemes(e);
    }
    bool known = false;
    for (int i = 0; i < e->source_count; i++)
        known |= !strcmp(e->sources[i], lnk_host);
    if (!known && e->source_count < MAX_SOURCES)
        mime_strlcpy(e->sources[e->source_count++], lnk_host, MIME_PATH_MAX);
    mime_strlcpy(e->aumid, link.aumid, sizeof(e->aumid));
    mime_strlcpy(e->name, name, sizeof(e->name));
    mime_strlcpy(e->comment, link.description, sizeof(e->comment));
    mime_strlcpy(e->program, program_host, sizeof(e->program));
    mime_strlcpy(e->arguments, link.arguments, sizeof(e->arguments));
    make_exec(e->exec, sizeof(e->exec), e->program, e->arguments, e->schemes);
    e->path[0] = 0;
    if (link.directory[0]) {
        char directory[MIME_PATH_MAX];
        expand(link.directory, directory, sizeof(directory));
        if (!resolve_guest_path(directory, e->path, sizeof(e->path)))
            e->path[0] = 0;
    }
    /* uses the program's identity as both window class and desktop entry ID. */
    if (link.aumid[0])
        mime_strlcpy(e->window_class, id, sizeof(e->window_class));
    else
        e->window_class[0] = 0;
    e->icon_file[0] = 0;
    make_icon(&link, program_host, id, e->icon_file, sizeof(e->icon_file));
    if (write_entry(e) >= 0 && created)
        mime_info("desktop: %s for %s", e->desktop_file, lnk_host);
}

/* ------------------------------------------------------------------ watching */

static void add_pending(const char *path)
{
    uint64_t due = mime_now_ns() / 1000000 + SETTLE_MS;
    for (int i = 0; i < g_pending_count; i++)
        if (!strcmp(g_pending[i].path, path)) {
            g_pending[i].due = due;
            return;
        }
    if (g_pending_count < MAX_PENDING) {
        mime_strlcpy(g_pending[g_pending_count].path, path, MIME_PATH_MAX);
        g_pending[g_pending_count].due = due;
        g_pending[g_pending_count].tries = 0;
        g_pending_count++;
    }
}

static bool is_lnk(const char *name)
{
    size_t n = strlen(name);
    return n > 4 && !strcasecmp(name + n - 4, ".lnk");
}

static void watch_tree(const char *path, int depth, bool initial)
{
    if (g_watch_count < MAX_WATCHES) {
        int wd = inotify_add_watch(g_inotify, path,
                                   IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_CREATE | IN_DELETE_SELF);
        if (wd >= 0) {
            bool known = false;
            for (int i = 0; i < g_watch_count; i++)
                if (g_watches[i].wd == wd) {
                    mime_strlcpy(g_watches[i].path, path, MIME_PATH_MAX);
                    known = true;
                }
            if (!known) {
                g_watches[g_watch_count].wd = wd;
                mime_strlcpy(g_watches[g_watch_count].path, path, MIME_PATH_MAX);
                g_watches[g_watch_count].depth = depth;
                g_watch_count++;
            }
        }
    }
    DIR *dir = opendir(path);
    if (!dir)
        return;
    for (struct dirent *e; (e = readdir(dir));) {
        if (e->d_name[0] == '.')
            continue;
        char child[MIME_PATH_MAX * 2];
        snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        if (strlen(child) >= MIME_PATH_MAX)
            continue;
        struct stat st;
        if (stat(child, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode) && depth > 0)
            watch_tree(child, depth - 1, initial);
        else if (S_ISREG(st.st_mode) && is_lnk(e->d_name)) {
            if (initial)
                process_link(child);
            else
                add_pending(child);
        }
    }
    closedir(dir);
}

static void handle_event(const struct inotify_event *ev)
{
    const char *dir = nullptr;
    int depth = 0;
    for (int i = 0; i < g_watch_count; i++)
        if (g_watches[i].wd == ev->wd) {
            dir = g_watches[i].path;
            depth = g_watches[i].depth;
        }
    if (!dir)
        return;
    if (ev->mask & IN_DELETE_SELF) {
        size_t n = strlen(dir);
        for (Entry *e = g_entries; e;) {
            Entry *next = e->next;
            for (int i = 0; i < e->source_count;)
                if (!strncmp(e->sources[i], dir, n) && e->sources[i][n] == '/') {
                    memmove(e->sources[i], e->sources[i + 1], (size_t)(e->source_count - i - 1) * sizeof(e->sources[0]));
                    e->source_count--;
                } else {
                    i++;
                }
            if (!e->source_count)
                drop_entry(e);
            e = next;
        }
        return;
    }
    if (!ev->len)
        return;
    char path[MIME_PATH_MAX * 2];
    snprintf(path, sizeof(path), "%s/%s", dir, ev->name);
    if (strlen(path) >= MIME_PATH_MAX)
        return;
    if (ev->mask & IN_ISDIR) {
        if ((ev->mask & (IN_CREATE | IN_MOVED_TO)) && depth > 0)
            watch_tree(path, depth - 1, false);
        return;
    }
    if (!is_lnk(ev->name))
        return;
    if (ev->mask & (IN_CLOSE_WRITE | IN_MOVED_TO))
        add_pending(path);
    else if (ev->mask & (IN_DELETE | IN_MOVED_FROM))
        remove_source(path);
}

/* waits after writes so partially written shortcuts are not parsed. */
static void run_pending(void)
{
    uint64_t now = mime_now_ns() / 1000000;
    for (int i = 0; i < g_pending_count;) {
        if (g_pending[i].due > now) {
            i++;
            continue;
        }
        char path[MIME_PATH_MAX];
        mime_strlcpy(path, g_pending[i].path, sizeof(path));
        memmove(&g_pending[i], &g_pending[i + 1], (size_t)(g_pending_count - i - 1) * sizeof(g_pending[0]));
        g_pending_count--;
        process_link(path);
    }
}

/* removes managed entries whose shortcuts no longer exist. */
static void reconcile(void)
{
    char dir[MIME_PATH_MAX];
    applications_directory(dir, sizeof(dir));
    int fd = desktop_directory(dir);
    if (fd < 0)
        return;
    DIR *d = fdopendir(fd);
    if (!d) {
        close(fd);
        return;
    }
    for (struct dirent *e; (e = readdir(d));) {
        bool alias = !strncmp(e->d_name, MIME_DESKTOP_NAMESPACE, sizeof(MIME_DESKTOP_NAMESPACE) - 1);
        const char *base = alias ? e->d_name + sizeof(MIME_DESKTOP_NAMESPACE) - 1 : e->d_name;
        size_t n = strlen(base);
        char id[200], marker[256];
        if ((strncmp(base, "mime.", 5) && strncmp(base, "mime-", 5)) ||
            n <= 8 || n - 8 >= sizeof(id) || strcmp(base + n - 8, ".desktop"))
            continue;
        memcpy(id, base, n - 8);
        id[n - 8] = 0;
        if (find_entry(id))
            continue;
        if (alias)
            snprintf(marker, sizeof(marker), "\nX-Mime-AliasFor=%s.desktop\n", id);
        else
            mime_strlcpy(marker, MIME_MANAGED_MARK, sizeof(marker));
        if (alias) {
            if (desktop_alias_owned(fd, e->d_name, e->d_name) && desktop_remove_alias(fd, e->d_name, marker) < 0)
                mime_warn("desktop: could not remove %s", e->d_name);
            continue;
        }
        char *entry = nullptr;
        if (desktop_existing(fd, e->d_name, marker, &entry) == 1 && unlinkat(fd, e->d_name, 0) == 0) {
            char icon[MIME_PATH_MAX * 2];
            static const uint32_t sizes[] = {16, 22, 24, 32, 36, 48, 64, 72, 96, 128, 192, 256, 512};
            for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
                snprintf(icon, sizeof(icon), "%s/icons/hicolor/%ux%u/apps/%s.png", g_data, sizes[i], sizes[i], id);
                if (names_icon(entry, icon))
                    unlink(icon);
            }
            mime_info("desktop: removed %s, its shortcut is gone", e->d_name);
        }
        free(entry);
    }
    closedir(d);
}

static bool alias_in_file(const char *path, const char *id)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return errno != ENOENT && errno != ENOTDIR;
    struct stat st;
    bool match = fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > 16 * 1024 * 1024;
    char buf[8192];
    size_t carry = 0, length = strlen(id), scanned = 0;
    while (!match && scanned <= 16 * 1024 * 1024) {
        ssize_t n = read(fd, buf + carry, sizeof(buf) - carry);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            match = n < 0;
            break;
        }
        size_t bytes = carry + n;
        scanned += n;
        match = memmem(buf, bytes, id, length) != nullptr;
        carry = bytes < length - 1 ? bytes : length - 1;
        memmove(buf, buf + bytes - carry, carry);
    }
    match |= scanned > 16 * 1024 * 1024;
    close(fd);
    if (match)
        mime_warn("desktop: keeping %s, referenced by or unable to check %s", id, path);
    return match;
}

static bool alias_in_defaults(const char *path, const char *id)
{
    DIR *dir = opendir(path);
    if (!dir)
        return errno != ENOENT && errno != ENOTDIR;
    bool found = false;
    for (struct dirent *e; !found && (e = readdir(dir));) {
        size_t n = strlen(e->d_name);
        if (strcmp(e->d_name, "defaults.list") && strcmp(e->d_name, "mimeapps.list") &&
            (n <= 14 || strcmp(e->d_name + n - 14, "-mimeapps.list")))
            continue;
        char file[MIME_PATH_MAX + 256];
        snprintf(file, sizeof(file), "%s/%s", path, e->d_name);
        found = alias_in_file(file, id);
    }
    closedir(dir);
    return found;
}

static bool alias_referenced(const char *applications, const char *id)
{
    const char *home = getenv("HOME");
    const char *config = getenv("XDG_CONFIG_HOME");
    char path[MIME_PATH_MAX];
    if (!config || config[0] != '/') {
        snprintf(path, sizeof(path), "%s/.config", home ? home : "");
        config = path;
    }
    if (alias_in_defaults(applications, id) || alias_in_defaults(config, id))
        return true;
    const char *launchers[] = {"plasmashellrc", "plasma-org.kde.plasma.desktop-appletsrc", "dconf/user"};
    for (size_t i = 0; i < sizeof(launchers) / sizeof(launchers[0]); i++) {
        char file[MIME_PATH_MAX + 64];
        snprintf(file, sizeof(file), "%s/%s", config, launchers[i]);
        if (alias_in_file(file, id))
            return true;
    }
    for (size_t data = 0; data < 2; data++) {
        const char *dirs = getenv(data ? "XDG_DATA_DIRS" : "XDG_CONFIG_DIRS");
        if (!dirs || !*dirs)
            dirs = data ? "/usr/local/share:/usr/share" : "/etc/xdg";
        for (const char *part = dirs; *part;) {
            const char *end = strchrnul(part, ':');
            if (*part == '/' && end - part < MIME_PATH_MAX - 16) {
                char directory[MIME_PATH_MAX];
                snprintf(directory, sizeof(directory), "%.*s%s", (int)(end - part), part, data ? "/applications" : "");
                if (alias_in_defaults(directory, id))
                    return true;
            }
            part = *end ? end + 1 : end;
        }
    }
    return false;
}

/* Run with the machine stopped before rolling back the exporter. The marker
 * identifies the canonical entry, and the recorded inode proves ownership. */
int mime_cmd_remove_desktop_aliases(const MimePaths *paths, int argc, char **argv)
{
    if (argc != 0)
        return 2;
    int lock = mime_instance_lock(paths, nullptr);
    if (lock < 0) {
        mime_error("desktop alias removal requires the machine to be stopped");
        return 1;
    }
    char data[MIME_PATH_MAX], path[MIME_PATH_MAX + 16];
    mime_desktop_data(data, sizeof(data));
    snprintf(path, sizeof(path), "%s/applications", data);
    int fd = desktop_directory(path);
    bool ok = fd >= 0 || errno == ENOENT;
    if (fd >= 0) {
        DIR *d = fdopendir(fd);
        if (!d) {
            close(fd);
            ok = false;
        } else {
            for (;;) {
                errno = 0;
                struct dirent *entry = readdir(d);
                if (!entry) {
                    ok &= errno == 0;
                    break;
                }
                const char *name = entry->d_name;
                if (strncmp(name, MIME_DESKTOP_NAMESPACE, sizeof(MIME_DESKTOP_NAMESPACE) - 1))
                    continue;
                const char *base = name + sizeof(MIME_DESKTOP_NAMESPACE) - 1;
                size_t n = strlen(base);
                if (n <= 8 || strcmp(base + n - 8, ".desktop") ||
                    (strncmp(base, "mime-", 5) && strncmp(base, "mime.", 5)))
                    continue;
                char marker[320];
                struct stat identity;
                snprintf(marker, sizeof(marker), "\nX-Mime-AliasFor=%s\n", base);
                if (desktop_inspect(fd, name, marker, nullptr, &identity) != 1) {
                    snprintf(marker, sizeof(marker), "\nX-Mime-ProtocolAliasFor=%s\n", base);
                    if (desktop_inspect(fd, name, marker, nullptr, &identity) != 1)
                        continue;
                }
                if (!desktop_alias_owned(fd, name, name)) {
                    mime_warn("desktop: keeping %s, ownership was not recorded", name);
                    ok = false;
                    continue;
                }
                if (alias_referenced(path, name)) {
                    mime_warn("desktop: keeping %s, check desktop references before removing it", name);
                    ok = false;
                    continue;
                }
                mime_info("desktop: removing compatibility ID %s (canonical ID %s)", name, base);
                if (desktop_retire_alias(fd, name, marker, &identity, nullptr) < 0) {
                    mime_warn("desktop: could not remove %s: %s", name, strerror(errno));
                    ok = false;
                }
            }
            if (fsync(fd) < 0)
                ok = false;
            closedir(d);
        }
    }
    close(lock);
    return ok ? 0 : 1;
}

static void *watch_main(void *arg)
{
    mime_set_thread_name("mime-desktop");
    char user_profile[MIME_PATH_MAX];
    const char *roots_guest[] = {"C:\\Users\\%U\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs",
                                 "C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs", "C:\\Users\\%U\\Desktop",
                                 "C:\\Users\\Public\\Desktop"};
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < sizeof(roots_guest) / sizeof(roots_guest[0]); i++) {
        expand(roots_guest[i], user_profile, sizeof(user_profile));
        char host[MIME_PATH_MAX];
        if (resolve_guest_path(user_profile, host, sizeof(host)))
            watch_tree(host, MAX_DEPTH, true);
    }
    reconcile();
    pthread_mutex_unlock(&g_lock);
    mime_info("desktop: shortcuts of the guest are entries of %s/applications", g_data);
    char buffer[8192] __attribute__((aligned(__alignof__(struct inotify_event))));
    for (;;) {
        int timeout = -1;
        pthread_mutex_lock(&g_lock);
        if (g_pending_count) {
            uint64_t now = mime_now_ns() / 1000000, due = UINT64_MAX;
            for (int i = 0; i < g_pending_count; i++)
                if (g_pending[i].due < due)
                    due = g_pending[i].due;
            timeout = due > now ? (int)(due - now) : 0;
        }
        pthread_mutex_unlock(&g_lock);
        struct pollfd pfd = {.fd = g_inotify, .events = POLLIN};
        int r = poll(&pfd, 1, timeout);
        pthread_mutex_lock(&g_lock);
        if (r > 0) {
            ssize_t got = read(g_inotify, buffer, sizeof(buffer));
            for (ssize_t at = 0; got > 0 && at < got;) {
                const struct inotify_event *ev = (const struct inotify_event *)(buffer + at);
                handle_event(ev);
                at += (ssize_t)sizeof(*ev) + ev->len;
            }
        }
        run_pending();
        pthread_mutex_unlock(&g_lock);
    }
    return nullptr;
}

/* ------------------------------------------------------------------ the jump lists */

/* maps jump-list tasks to actions on the program's desktop entry. */
uint64_t mime_desktop_jump_list(const MimeShellJumpList *list)
{
    if (!__atomic_load_n(&g_running, __ATOMIC_ACQUIRE))
        return MIME_HC_STATUS_UNSUPPORTED;
    char aumid[160];
    mime_utf16_to_utf8(aumid, sizeof(aumid), list->aumid, 128);
    if (!aumid[0])
        return MIME_HC_STATUS_INVALID;
    pthread_mutex_lock(&g_lock);
    TaskList *t = find_tasks(aumid);
    if (!t) {
        t = mime_xcalloc(1, sizeof(*t));
        mime_strlcpy(t->aumid, aumid, sizeof(t->aumid));
        t->next = g_tasks;
        g_tasks = t;
    }
    t->count = 0;
    uint32_t count = list->task_count < MIME_JUMPLIST_TASKS ? list->task_count : MIME_JUMPLIST_TASKS;
    for (uint32_t i = 0; i < count; i++) {
        const MimeJumpTask *task = &list->tasks[i];
        char title[128], path[MIME_PATH_MAX], guest[MIME_PATH_MAX], arguments[1100], host[MIME_PATH_MAX];
        mime_utf16_to_utf8(title, sizeof(title), task->title, 64);
        mime_utf16_to_utf8(guest, sizeof(guest), task->path, 260);
        mime_utf16_to_utf8(arguments, sizeof(arguments), task->arguments, 260);
        expand(guest, path, sizeof(path));
        if (!title[0] || !resolve_guest_path(path, host, sizeof(host)))
            continue;
        Task *out = &t->tasks[t->count++];
        mime_strlcpy(out->title, title, sizeof(out->title));
        make_exec(out->exec, sizeof(out->exec), host, arguments, nullptr);
    }
    uint64_t status = MIME_HC_STATUS_OK;
    for (Entry *e = g_entries; e; e = e->next)
        if (!strcmp(e->aumid, aumid) && write_entry(e) < 0)
            status = MIME_HC_STATUS_IO_ERROR;
    pthread_mutex_unlock(&g_lock);
    return status;
}

/* ------------------------------------------------------------------ the protocols */

/*
 * gives each scheme to the entry of the program that answers it in the guest, the one without arguments first, so
 * the desktop names the program and shows its icon when the browser asks to open such an address. taken is set for
 * the schemes that found an entry. true when an entry changed.
 */
bool mime_desktop_protocols(uint32_t count, const char (*scheme)[40], const char (*program)[MIME_PATH_MAX],
                            const char (*partial)[40], uint32_t seen_count, bool *taken)
{
    memset(taken, 0, count * sizeof(*taken));
    if (!__atomic_load_n(&g_running, __ATOMIC_ACQUIRE))
        return false;
    Entry *owner[MIME_PROTOCOLS] = {};
    bool changed = false;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < count; i++) {
        char host[MIME_PATH_MAX];
        if (!program[i][0] || !resolve_guest_path(program[i], host, sizeof(host)))
            continue;
        for (Entry *e = g_entries; e; e = e->next)
            if (!strcmp(e->program, host) && (!owner[i] || (!e->arguments[0] && owner[i]->arguments[0])))
                owner[i] = e;
    }
    for (Entry *e = g_entries; e; e = e->next) {
        char schemes[sizeof(e->schemes)] = "";
        if (partial) {
            char previous[sizeof(e->schemes)], *save = nullptr;
            mime_strlcpy(previous, e->schemes, sizeof(previous));
            for (char *p = strtok_r(previous, ",", &save); p; p = strtok_r(nullptr, ",", &save)) {
                bool observed = false;
                for (uint32_t j = 0; j < seen_count && !observed; j++)
                    observed = !strcmp(p, partial[j]);
                if (!observed) {
                    size_t used = strlen(schemes);
                    snprintf(schemes + used, sizeof(schemes) - used, "%s%s", used ? "," : "", p);
                }
            }
        }
        for (uint32_t i = 0; i < count; i++)
            if (owner[i] == e && strlen(schemes) + strlen(scheme[i]) + 2 < sizeof(schemes)) {
                size_t n = strlen(schemes);
                snprintf(schemes + n, sizeof(schemes) - n, "%s%s", n ? "," : "", scheme[i]);
                taken[i] = true;
            }
        if (!e->published || strcmp(schemes, e->schemes)) {
            mime_strlcpy(e->schemes, schemes, sizeof(e->schemes));
            make_exec(e->exec, sizeof(e->exec), e->program, e->arguments, e->schemes);
            changed |= write_entry(e) > 0;
            if (!e->published)
                for (uint32_t i = 0; i < count; i++)
                    if (owner[i] == e)
                        taken[i] = false;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return changed;
}

/* ------------------------------------------------------------------ start */

/*
 * the mime on PATH when it is this one, as wine writes its menu entries, so an entry outlives the binary an update
 * replaces: a store path of nix goes away, /run/current-system/sw/bin/mime stays.
 */
bool mime_desktop_exe(char *out, size_t size)
{
    char self[MIME_PATH_MAX];
    if (!realpath("/proc/self/exe", self))
        return false;
    const char *path = getenv("PATH");
    while (path && *path) {
        const char *end = strchrnul(path, ':');
        char candidate[MIME_PATH_MAX], resolved[MIME_PATH_MAX];
        int length = (int)(end - path);
        if (path[0] == '/' && (size_t)length + sizeof("/mime") <= sizeof(candidate)) {
            snprintf(candidate, sizeof(candidate), "%.*s/mime", length, path);
            if (realpath(candidate, resolved) && !strcmp(resolved, self)) {
                mime_strlcpy(out, candidate, size);
                return true;
            }
        }
        path = *end ? end + 1 : end;
    }
    mime_strlcpy(out, self, size);
    return true;
}

void mime_ui_desktop_start(const MimePaths *paths)
{
    if (!setting_enabled(paths))
        return;
    g_paths = paths;
    MimeIdentity id;
    if (!mime_identity_load(paths, &id))
        return;
    mime_strlcpy(g_user, id.user_name, sizeof(g_user));
    mime_desktop_data(g_data, sizeof(g_data));
    if (!mime_desktop_exe(g_exe, sizeof(g_exe)))
        return;
    g_inotify = inotify_init1(IN_CLOEXEC);
    if (g_inotify < 0)
        return;
    pthread_t thread;
    if (pthread_create(&thread, nullptr, watch_main, nullptr) != 0)
        return;
    pthread_detach(thread);
    __atomic_store_n(&g_running, true, __ATOMIC_RELEASE);
}
