#include "mime_svc_nt.h"

    .text
    .globl MimeMapViewOfSection32
MimeMapViewOfSection32:
#if defined(__aarch64__)
    svc #MIME_SVC_MimeMapViewOfSection32
#else
    movq %rcx, %r10
    movl $MIME_SVC_MimeMapViewOfSection32, %eax
    testb $1, 0x7FFE0308
    jne 1f
    syscall
    ret
1:  int $0x2e
#endif
    ret
