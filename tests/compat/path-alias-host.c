/* Host regression: a relocated drive_c must retain its C: identity after realpath(). */
#include "mime_host.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *mounted_root;
static unsigned failures;
void *mime_xcalloc(size_t count, size_t size)
{
    void *p = calloc(count, size);
    assert(p);
    return p;
}
size_t mime_drives_scan(const MimePaths *paths, bool assign, MimeHostDrive *out, size_t max)
{
    (void)paths;
    assert(!assign);
    if (!mounted_root || !max)
        return 0;
    out[0].letter = 'D';
    snprintf(out[0].root, sizeof(out[0].root), "%s", mounted_root);
    return 1;
}
size_t mime_strlcpy(char *dst, const char *src, size_t size)
{
    size_t n = strlen(src);
    if (size) {
        size_t copy = n < size - 1 ? n : size - 1;
        memcpy(dst, src, copy);
        dst[copy] = 0;
    }
    return n;
}
void *mime_read_file(const char *path, size_t *size_out)
{
    (void)path;
    (void)size_out;
    return nullptr;
}
bool mime_dir_exists(const char *path)
{
    (void)path;
    return false;
}
static void check(const MimePaths *paths, const char *input, const char *expected, const char *label)
{
    char output[MIME_PATH_MAX * 2];
    mime_paths_to_guest(paths, input, output, sizeof(output));
    bool ok = strcmp(output, expected) == 0;
    printf("%s %s: %s\n", ok ? "PASS" : "FAIL", label, output);
    failures += !ok;
}
static void host_expected(const char *path, char *out)
{
    strcpy(out, "Z:");
    for (size_t i = 0; path[i]; i++)
        out[i + 2] = path[i] == '/' ? '\\' : path[i];
    out[strlen(path) + 2] = 0;
}
int main(int argc, char **argv)
{
    assert(argc == 3);
    MimePaths paths = {};
    snprintf(paths.drive_c, sizeof(paths.drive_c), "%s", argv[1]);
    char input[MIME_PATH_MAX], expected[MIME_PATH_MAX * 2];
    check(&paths, argv[1], "C:\\", "lexical root");
    snprintf(input, sizeof(input), "%s/Program Files/app.exe", argv[1]);
    check(&paths, input, "C:\\Program Files\\app.exe", "legacy host entry");
    check(&paths, argv[2], "C:\\", "canonical root");
    snprintf(input, sizeof(input), "%s/Program Files/app.exe", argv[2]);
    check(&paths, input, "C:\\Program Files\\app.exe", "resolved host entry");
    snprintf(input, sizeof(input), "%s/not-yet-created/file", argv[2]);
    check(&paths, input, "C:\\not-yet-created\\file", "future child path");
    snprintf(input, sizeof(input), "%s-other/file", argv[2]);
    host_expected(input, expected);
    check(&paths, input, expected, "canonical sibling stays Z");
    snprintf(input, sizeof(input), "%s-other/file", argv[1]);
    host_expected(input, expected);
    check(&paths, input, expected, "lexical sibling stays Z");
    mounted_root = argv[2];
    snprintf(input, sizeof(input), "%s/file", argv[2]);
    check(&paths, input, "C:\\file", "C takes priority over host mounts");
    mounted_root = "/test-volume";
    check(&paths, "/test-volume/file", "D:\\file", "other drive unchanged");
    mounted_root = nullptr;
    check(&paths, "/unrelated/file", "Z:\\unrelated\\file", "unrelated path unchanged");
    snprintf(paths.drive_c, sizeof(paths.drive_c), "%s/missing-root", argv[2]);
    snprintf(input, sizeof(input), "%s/missing-root/file", argv[2]);
    check(&paths, input, "C:\\file", "uncreated C retains lexical mapping");
    check(&paths, "/unrelated/file", "Z:\\unrelated\\file", "failed realpath falls back safely");
    return failures ? 1 : 0;
}
