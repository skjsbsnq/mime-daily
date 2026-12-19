/* Host check: legacy C: profile mapping, drive mapping, and Z: fallback. */
#include <assert.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static const char *mounted_root;

size_t mime_drives_scan(const MimePaths *paths, bool assign, MimeHostDrive *out, size_t max)
{
    (void)paths;
    (void)assign;
    if (!mounted_root || !max)
        return 0;
    out[0].letter = 'D';
    snprintf(out[0].root, sizeof(out[0].root), "%s", mounted_root);
    return 1;
}

bool mime_paths_drive_root(const MimePaths *paths, char letter, char *out, size_t size)
{
    letter = (char)toupper((unsigned char)letter);
    if (letter == 'C') {
        mime_strlcpy(out, paths->drive_c, size);
        return true;
    }
    if (letter == 'Z') {
        mime_strlcpy(out, "", size);
        return true;
    }
    if (letter == 'D' && mounted_root) {
        mime_strlcpy(out, mounted_root, size);
        return true;
    }
    return false;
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

static void to_guest(const MimePaths *paths, const char *input, const char *expected, const char *label)
{
    char out[MIME_PATH_MAX * 2];
    memset(out, 0, sizeof(out));
    mime_paths_to_guest(paths, input, out, sizeof(out));
    bool ok = strcmp(out, expected) == 0;
    printf("%s %s: %s\n", ok ? "PASS" : "FAIL", label, out);
    failures += !ok;
}

static void to_host(const MimePaths *paths, const char *input, const char *expected, const char *label)
{
    char out[MIME_PATH_MAX * 3];
    bool mapped = mime_paths_to_host(paths, input, out, sizeof(out));
    bool ok = mapped && strcmp(out, expected) == 0;
    printf("%s %s: %s\n", ok ? "PASS" : "FAIL", label, mapped ? out : "(unmapped)");
    failures += !ok;
}

static void host_z(const char *path, char *out)
{
    strcpy(out, "Z:");
    for (size_t i = 0; path[i]; i++)
        out[i + 2] = path[i] == '/' ? '\\' : path[i];
    out[strlen(path) + 2] = 0;
}

int main(void)
{
    MimePaths paths = {};
    snprintf(paths.data, sizeof(paths.data), "/tmp/mime-b2-paths-data");
    snprintf(paths.drive_c, sizeof(paths.drive_c), "%s/drive_c", paths.data);

    to_guest(&paths, paths.drive_c, "C:\\", "drive_c root");
    char input[MIME_PATH_MAX], expected[MIME_PATH_MAX * 2];
    snprintf(input, sizeof(input), "%s/Windows/notepad.exe", paths.drive_c);
    to_guest(&paths, input, "C:\\Windows\\notepad.exe", "drive_c file");
    to_guest(&paths, "/home/Alice/Documents/a.txt", "Z:\\home\\Alice\\Documents\\a.txt",
             "host home stays on Z:");
    to_guest(&paths, "/home/Alice/Documents", "Z:\\home\\Alice\\Documents", "host Documents stays on Z:");
    to_guest(&paths, "/etc/hosts", "Z:\\etc\\hosts", "host path Z: fallback");
    mounted_root = "/mnt/data";
    to_guest(&paths, "/mnt/data/file", "D:\\file", "mounted drive");
    mounted_root = nullptr;

    snprintf(expected, sizeof(expected), "%s/Users/Alice/Documents/a.txt", paths.drive_c);
    to_host(&paths, "C:\\Users\\Alice\\Documents\\a.txt", expected, "profile Documents stays under drive_c");
    snprintf(expected, sizeof(expected), "%s/Users/Alice/Desktop/report.txt", paths.drive_c);
    to_host(&paths, "C:\\Users\\Alice\\Desktop\\report.txt", expected, "profile Desktop stays under drive_c");
    snprintf(expected, sizeof(expected), "%s/Users/Alice/AppData/Local/Temp", paths.drive_c);
    to_host(&paths, "C:\\Users\\Alice\\AppData\\Local\\Temp", expected, "profile AppData stays under drive_c");
    snprintf(expected, sizeof(expected), "%s/Windows/notepad.exe", paths.drive_c);
    to_host(&paths, "c:/Windows/notepad.exe", expected, "C: forward slashes -> drive_c");
    to_host(&paths, "Z:\\home\\Alice\\Documents\\a.txt", "/home/Alice/Documents/a.txt", "Z: -> host absolute");
    mounted_root = "/mnt/data";
    to_host(&paths, "D:\\file", "/mnt/data/file", "mounted drive -> host root");
    mounted_root = nullptr;
    snprintf(expected, sizeof(expected), "%s/Windows", paths.drive_c);
    to_host(&paths, "C:\\Users\\Alice\\..\\..\\Windows", expected, "dot components stay within drive");
    to_host(&paths, "Z:\\etc\\hosts", "/etc/hosts", "Z: absolute host path");

    if (failures) {
        fprintf(stderr, "b2-paths-host: %u failure(s)\n", failures);
        return 1;
    }
    puts("b2-paths-host: PASS (legacy C: profile mapping, drive mapping, Z: fallback)");
    return 0;
}
