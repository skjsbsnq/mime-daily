/* Opt-in persistent wait precision. KeWaitObjects already supports exact
 * deadlines; this exposes that policy without changing the compatibility
 * default or an application's timeBeginPeriod bookkeeping. */
#ifndef MIME_TIMER_POLICY_H
#define MIME_TIMER_POLICY_H
#include "mime_host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline bool mime_timer_precise(const MimePaths *paths)
{
    char path[MIME_PATH_MAX];
    snprintf(path, sizeof(path), "%s/timer-precision", paths->data);
    size_t size = 0;
    char *value = mime_read_file(path, &size);
    bool precise = value && size == 8 && !memcmp(value, "precise\n", 8);
    free(value);
    return precise;
}

static inline bool mime_timer_set(const MimePaths *paths, const char *value)
{
    if (strcmp(value, "compatible") && strcmp(value, "precise"))
        return false;
    char path[MIME_PATH_MAX];
    snprintf(path, sizeof(path), "%s/timer-precision", paths->data);
    return mime_write_file(path, !strcmp(value, "precise") ? "precise\n" : "compatible\n",
                           !strcmp(value, "precise") ? 8 : 11);
}

static inline bool mime_timer_boot_args(char *out, size_t capacity, const char *args, bool precise)
{
    const char *original = args ? args : "";
    int n = snprintf(out, capacity, "%s%s", precise ? "precisetimers " : "", original);
    return n >= 0 && (size_t)n < capacity;
}
#endif
