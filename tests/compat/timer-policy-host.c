#include "../../host/timer_policy.h"
#include <assert.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    assert(argc == 2); /* a pre-created scratch directory, never a guest drive */
    MimePaths paths = {};
    snprintf(paths.data, sizeof(paths.data), "%s", argv[1]);
    assert(!mime_timer_precise(&paths));
    assert(mime_timer_set(&paths, "precise") && mime_timer_precise(&paths));
    assert(!mime_timer_set(&paths, "invalid") && mime_timer_precise(&paths));
    assert(mime_timer_set(&paths, "compatible") && !mime_timer_precise(&paths));
    char path[MIME_PATH_MAX]; snprintf(path, sizeof(path), "%s/timer-precision", paths.data);
    assert(mime_write_file(path, "precise\njunk", 12) && !mime_timer_precise(&paths));
    assert(unlink(path) == 0);
    char args[256];
    assert(mime_timer_boot_args(args, sizeof(args), NULL, false) && !args[0]);
    assert(mime_timer_boot_args(args, sizeof(args), "trace-exceptions", true));
    assert(!strcmp(args, "precisetimers trace-exceptions"));
    assert(mime_timer_boot_args(args, sizeof(args), "noidlespin", false) && !strcmp(args, "noidlespin"));
    char long_args[256]; memset(long_args, 'x', 255); long_args[255] = 0;
    assert(mime_timer_boot_args(args, sizeof(args), long_args, false));
    assert(!mime_timer_boot_args(args, sizeof(args), long_args, true));
    puts("PASS timer-policy persistence, invalid value preservation, boot arguments and overflow");
}
