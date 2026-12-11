#ifndef MIME_KMT_SYSCALLS_H
#define MIME_KMT_SYSCALLS_H

#include <mime/ntuser.h>

/* The WOW dispatcher tags native service arguments to select the x86 packet layout. */
#define MIME_KMT_WOW_POINTER 0x8000000000000000ull

#define CreateSynchronizationObject2 CreateSynchronizationObject
#define KMT_SYSCALL(name) NtGdiDdDDI##name
#define KMT_API(name, type) W32KAPI NTSTATUS NTAPI KMT_SYSCALL(name)(PVOID);
#include <mime/kmt_api.inc>
#undef KMT_API
#undef KMT_SYSCALL
#undef CreateSynchronizationObject2

#endif
