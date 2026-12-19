/* Host check: XDG user directories, profile mapping, local user= and Z: fallback. */
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../host/paths.c"

/* only what paths.c needs; the test never touches a real VM or daily drive. */
void mime_log(MimeLogLevel level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
}

void *mime_xcalloc(size_t count, size_t size)
{
    void *p = calloc(count, size);
    assert(p);
    return p;
}

size_t mime_drives_scan(const MimePaths *paths, bool assign, MimeHostDrive *out, size_t max)
{
    (void)paths;
    (void)assign;
    (void)out;
    (void)max;
    return 0;
}

bool mime_paths_drive_root(const MimePaths *paths, char letter, char *out, size_t size)
{
    letter = (char)toupper((unsigned char)letter);
    if (letter == 'C' || letter == 'Z') {
        mime_strlcpy(out, letter == 'C' ? paths->drive_c : "", size);
        return true;
    }
    return false;
}

bool mime_dir_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

void *mime_read_file(const char *path, size_t *size_out)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return nullptr;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return nullptr;
    }
    long length = ftell(f);
    if (length < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return nullptr;
    }
    char *data = malloc((size_t)length + 1);
    if (!data) {
        fclose(f);
        return nullptr;
    }
    size_t got = fread(data, 1, (size_t)length, f);
    fclose(f);
    data[got] = 0;
    if (size_out)
        *size_out = got;
    return data;
}

size_t mime_strlcpy(char *dst, const char *src, size_t size)
{
    size_t length = strlen(src);
    if (size) {
        size_t copy = length < size - 1 ? length : size - 1;
        memcpy(dst, src, copy);
        dst[copy] = 0;
    }
    return length;
}

bool mime_mkdir_p(const char *path, unsigned mode)
{
    (void)path;
    (void)mode;
    return true;
}

static unsigned failures;

static void make_dir(const char *path)
{
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "mkdir %s: %s\n", path, strerror(errno));
        exit(2);
    }
}

static void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    assert(f);
    fputs(text, f);
    fclose(f);
}

static void check_text(const char *label, const char *actual, const char *expected)
{
    bool ok = strcmp(actual, expected) == 0;
    printf("%s %s: %s\n", ok ? "PASS" : "FAIL", label, actual);
    failures += !ok;
}

static void to_guest(const MimePaths *paths, const char *input, const char *expected, const char *label)
{
    char out[MIME_PATH_MAX * 2];
    bool ok = mime_paths_to_guest(paths, input, out, sizeof(out));
    if (!ok) {
        printf("%s %s: unexpected false\n", "FAIL", label);
        failures++;
        return;
    }
    check_text(label, out, expected);
}

static void guest_rejected(const MimePaths *paths, const char *input, const char *label)
{
    char out[MIME_PATH_MAX * 2];
    memset(out, 'x', sizeof(out));
    bool ok = mime_paths_to_guest(paths, input, out, sizeof(out));
    bool good = !ok && out[0] == 0;
    printf("%s %s: rejected=%d empty=%d\n", good ? "PASS" : "FAIL", label, !ok, out[0] == 0);
    failures += !good;
}

static void to_host(const MimePaths *paths, const char *input, const char *expected, const char *label)
{
    char out[MIME_PATH_MAX * 3];
    bool ok = mime_paths_to_host(paths, input, out, sizeof(out));
    if (!ok) {
        printf("%s %s: unexpected false\n", "FAIL", label);
        failures++;
        return;
    }
    check_text(label, out, expected);
}

int main(void)
{
    char tmpl[] = "/tmp/mime-b2-paths-XXXXXX";
    assert(mkdtemp(tmpl));
    char root[PATH_MAX];
    assert(realpath(tmpl, root));

    char home[MIME_PATH_MAX], drive_c[MIME_PATH_MAX], data[MIME_PATH_MAX];
    snprintf(home, sizeof(home), "%s/home", root);
    snprintf(drive_c, sizeof(drive_c), "%s/drive_c", root);
    snprintf(data, sizeof(data), "%s/data", root);
    make_dir(home);
    make_dir(drive_c);
    make_dir(data);
    char p[MIME_PATH_MAX];
    snprintf(p, sizeof(p), "%s/.config", home);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/My Desk", home);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/Docs", home);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/Downloads", home);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/Music", home);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/Videos", home);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/Videos/all", home);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/other", home);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/Documents", home);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/Documents/Dev", home);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/Pictures", root);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/Windows", drive_c);
    make_dir(p);

    char dirs_file[MIME_PATH_MAX], cfg[MIME_PATH_MAX];
    snprintf(dirs_file, sizeof(dirs_file), "%s/.config/user-dirs.dirs", home);
    snprintf(cfg, sizeof(cfg),
             "# comment\n"
             "XDG_DESKTOP_DIR=\"$HOME/My\\ Desk\"\n"
             "XDG_DOCUMENTS_DIR=\"$HOME/Docs\"\n"
             "XDG_DOWNLOAD_DIR=\"$HOME/Downloads\"\n"
             "XDG_MUSIC_DIR=\"$HOME/Music\"\n"
             "XDG_PICTURES_DIR=\"%s/Pictures\"\n"
             "XDG_VIDEOS_DIR=\"$HOME/Videos/all\"\n",
             root);
    write_text(dirs_file, cfg);
    char ini[MIME_PATH_MAX];
    snprintf(ini, sizeof(ini), "%s/machine.ini", data);
    write_text(ini, "user=Alice\r\n");

    unsetenv("XDG_CONFIG_HOME");
    setenv("HOME", home, 1);

    MimePaths paths = {};
    mime_strlcpy(paths.home, home, sizeof(paths.home));
    mime_strlcpy(paths.drive_c, drive_c, sizeof(paths.drive_c));
    mime_strlcpy(paths.data, data, sizeof(paths.data));
    load_xdg_user_dirs(&paths);

    assert(strcmp(mime_xdg_win_name(0), "Desktop") == 0);
    assert(strcmp(mime_xdg_win_name(5), "Videos") == 0);
    assert(mime_xdg_win_name(6) == nullptr);
    assert(mime_paths_is_win_private("AppData"));
    assert(mime_paths_is_win_private("ntuser.dat.LOG1"));
    assert(!mime_paths_is_win_private("Desktop"));
    assert(mime_paths_is_win_private("ntuser.dat"));

    char expected_xdg[MIME_PATH_MAX];
    snprintf(expected_xdg, sizeof(expected_xdg), "%s/My Desk", home);
    check_text("xdg desktop escape/expansion", paths.xdg_dirs[0], expected_xdg);
    snprintf(expected_xdg, sizeof(expected_xdg), "%s/Pictures", root);
    check_text("xdg absolute pictures", paths.xdg_dirs[4], expected_xdg);
    snprintf(expected_xdg, sizeof(expected_xdg), "%s/Videos/all", home);
    check_text("xdg nested videos", paths.xdg_dirs[5], expected_xdg);

    char user[64];
    assert(mime_paths_user_name(&paths, user, sizeof(user)));
    check_text("machine.ini local user=", user, "Alice");
    write_text(ini, "user_name=Bob\n");
    assert(mime_paths_user_name(&paths, user, sizeof(user)));
    check_text("machine.ini user_name fallback", user, "Bob");
    unlink(ini);
    assert(mime_paths_user_name(&paths, user, sizeof(user)));
    assert(user[0] != 0);
    write_text(ini, "user=Alice\r\n");

    char input[MIME_PATH_MAX], expected[MIME_PATH_MAX * 2];
    to_guest(&paths, home, "C:\\Users\\Alice", "home root");
    snprintf(input, sizeof(input), "%s/My Desk/report.txt", home);
    to_guest(&paths, input, "C:\\Users\\Alice\\Desktop\\report.txt", "desktop xdg -> Desktop");
    snprintf(input, sizeof(input), "%s/Docs/a.txt", home);
    to_guest(&paths, input, "C:\\Users\\Alice\\Documents\\a.txt", "documents xdg");
    snprintf(input, sizeof(input), "%s/Videos/all/v.mp4", home);
    to_guest(&paths, input, "C:\\Users\\Alice\\Videos\\v.mp4", "videos nested xdg");
    snprintf(input, sizeof(input), "%s/Pictures/p.png", root);
    to_guest(&paths, input, "C:\\Users\\Alice\\Pictures\\p.png", "pictures absolute xdg");
    snprintf(input, sizeof(input), "%s/Downloads/d.bin", home);
    to_guest(&paths, input, "C:\\Users\\Alice\\Downloads\\d.bin", "downloads default xdg");
    snprintf(input, sizeof(input), "%s/other/file.txt", home);
    to_guest(&paths, input, "C:\\Users\\Alice\\other\\file.txt", "other home entry");
    snprintf(input, sizeof(input), "%s/Windows/notepad.exe", drive_c);
    to_guest(&paths, input, "C:\\Windows\\notepad.exe", "drive_c mapping");
    snprintf(input, sizeof(input), "%s/Documents/Dev/tool.exe", home);
    {
        char expected_z[MIME_PATH_MAX * 2] = "Z:";
        for (size_t i = 0; input[i]; i++)
            expected_z[i + 2] = input[i] == '/' ? '\\' : input[i];
        expected_z[strlen(input) + 2] = 0;
        to_guest(&paths, input, expected_z, "literal home Documents stays Z:");
    }
    to_guest(&paths, "/etc/hosts", "Z:\\etc\\hosts", "host path Z: fallback");
    snprintf(input, sizeof(input), "%s/AppData/Local/x", home);
    guest_rejected(&paths, input, "home win-private");
    snprintf(input, sizeof(input), "%s/ntuser.dat.LOG1", home);
    guest_rejected(&paths, input, "home NTUSER.DAT prefix");
    guest_rejected(&paths, "relative/path", "relative path rejected");

    char host_expected[MIME_PATH_MAX * 3];
    snprintf(host_expected, sizeof(host_expected), "%s/", home);
    to_host(&paths, "C:\\Users\\Alice", host_expected, "guest home roundtrip");
    snprintf(input, sizeof(input), "C:\\Users\\Alice\\Desktop\\report.txt");
    snprintf(host_expected, sizeof(host_expected), "%s/My Desk/report.txt", home);
    to_host(&paths, input, host_expected, "Desktop -> xdg dir");
    snprintf(host_expected, sizeof(host_expected), "%s/Docs/a.txt", home);
    to_host(&paths, "C:\\Users\\Alice\\Documents\\a.txt", host_expected, "Documents -> xdg dir");
    snprintf(host_expected, sizeof(host_expected), "%s/Videos/all/v.mp4", home);
    to_host(&paths, "C:\\Users\\Alice\\Videos\\v.mp4", host_expected, "Videos -> xdg dir");
    snprintf(host_expected, sizeof(host_expected), "%s/Pictures/p.png", root);
    to_host(&paths, "C:\\Users\\Alice\\Pictures\\p.png", host_expected, "Pictures -> absolute xdg dir");
    snprintf(host_expected, sizeof(host_expected), "%s/other/file.txt", home);
    to_host(&paths, "C:\\Users\\Alice\\Other\\file.txt", host_expected, "home entry case-insensitive");
    snprintf(host_expected, sizeof(host_expected), "%s/Windows/notepad.exe", drive_c);
    to_host(&paths, "c:/Windows/notepad.exe", host_expected, "C: forward slashes -> drive_c");
    to_host(&paths, "Z:\\etc\\hosts", "/etc/hosts", "Z: -> host absolute");
    snprintf(host_expected, sizeof(host_expected), "%s/Users/Alice/AppData/Local", drive_c);
    to_host(&paths, "C:\\Users\\Alice\\AppData\\Local", host_expected, "win-private stays under drive_c Users");

    /* a home without user-dirs.dirs keeps the windows names under home. */
    char home2[MIME_PATH_MAX];
    snprintf(home2, sizeof(home2), "%s/home2", root);
    make_dir(home2);
    MimePaths plain = {};
    mime_strlcpy(plain.home, home2, sizeof(plain.home));
    mime_strlcpy(plain.data, data, sizeof(plain.data));
    mime_strlcpy(plain.drive_c, drive_c, sizeof(plain.drive_c));
    mime_strlcpy(plain.xdg_dirs[0], "/stale", sizeof(plain.xdg_dirs[0]));
    load_xdg_user_dirs(&plain);
    snprintf(expected_xdg, sizeof(expected_xdg), "%s/Desktop", home2);
    check_text("default desktop without config", plain.xdg_dirs[0], expected_xdg);

    char command[PATH_MAX + 32];
    snprintf(command, sizeof(command), "rm -rf '%s'", root);
    if (system(command) != 0) {
        fprintf(stderr, "cleanup failed\n");
    }
    if (failures) {
        fprintf(stderr, "b2-paths-host: %u failure(s)\n", failures);
        return 1;
    }
    puts("b2-paths-host: PASS (XDG dirs, profile mapping, user=, Z: fallback)");
    return 0;
}
