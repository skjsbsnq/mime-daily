#ifndef MIME_NTOS_KEYED_H
#define MIME_NTOS_KEYED_H

enum { KEYED_BUCKETS = 32 };

typedef struct {
    LIST_ENTRY Queue[KEYED_BUCKETS][2];
} EXP_KEYED_EVENT;

typedef struct {
    LIST_ENTRY Link;
    KEVENT Event;
    PKPROCESS Process;
    ULONG_PTR Key;
    PLIST_ENTRY Queues;
    BOOLEAN WantsWait;
} EXP_KEYED_PARTICIPANT;

NTSTATUS KiWaitForKeyedEvent(EXP_KEYED_PARTICIPANT *entry, KPROCESSOR_MODE mode,
                             BOOLEAN alertable, PLARGE_INTEGER timeout);

#endif
