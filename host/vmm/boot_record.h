#ifndef MIME_BOOT_RECORD_H
#define MIME_BOOT_RECORD_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/stat.h>

enum MimeBootEvent {
    MIME_BOOT_READY, MIME_BOOT_DRIVER_START, MIME_BOOT_DRIVER_DONE, MIME_BOOT_DRIVER_FAILED,
    MIME_BOOT_CLEAN, MIME_BOOT_FORCE_REQUESTED, MIME_BOOT_FAILED, MIME_BOOT_HOST_STOP,
    MIME_BOOT_SHUTDOWN_FAILED, MIME_BOOT_FORCE_SNAPSHOT, MIME_BOOT_GUEST_HALT_ERROR
};

bool mime_boot_directory_protected(const struct stat *st);
void mime_boot_begin(const char *state_dir);
uint64_t mime_boot_note(enum MimeBootEvent event, uint64_t argument);

#endif
