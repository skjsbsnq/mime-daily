#ifndef MIME_PRESENTER_POLICY_H
#define MIME_PRESENTER_POLICY_H

#include "mime_host.h"
#include <stdlib.h>
#include <string.h>

static inline bool mime_presenter_buffered(const MimePaths *paths)
{
    char path[MIME_PATH_MAX];
    mime_path_join(path, sizeof(path), paths->data, "presenter-buffering");
    size_t size = 0;
    char *value = mime_read_file(path, &size);
    bool enabled = value && size == sizeof("expanded\n") - 1 && !memcmp(value, "expanded\n", size);
    free(value);
    return enabled;
}

static inline bool mime_presenter_set_buffering(const MimePaths *paths, const char *value)
{
    if (strcmp(value, "standard") && strcmp(value, "expanded"))
        return false;
    char path[MIME_PATH_MAX];
    mime_path_join(path, sizeof(path), paths->data, "presenter-buffering");
    return !strcmp(value, "expanded")
               ? mime_write_file(path, "expanded\n", sizeof("expanded\n") - 1)
               : mime_write_file(path, "standard\n", sizeof("standard\n") - 1);
}
#endif
