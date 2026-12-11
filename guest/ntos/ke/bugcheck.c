#include "../ntos.h"

typedef void (NTAPI *BUGCHECK_CALLBACK)(PVOID, ULONG);
typedef struct {
    LIST_ENTRY Entry;
    BUGCHECK_CALLBACK Routine;
    PVOID Buffer;
    ULONG Length;
    PUCHAR Component;
    ULONG_PTR Checksum;
    UCHAR State;
} BUGCHECK_RECORD;
MIME_FIELD_AT(BUGCHECK_RECORD, State, 0x38);

static LIST_ENTRY g_callbacks = {&g_callbacks, &g_callbacks};
/* The stopping CPU never waits on a lock that a faulting CPU might hold. */
static volatile LONG g_changing;
static BOOLEAN g_sealed;

static ULONG64 lock_callbacks(void)
{
    ULONG64 state = KiDisableInterrupts();
    while (__atomic_exchange_n(&g_changing, 1, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&g_changing, __ATOMIC_RELAXED))
            KiPause();
    return state;
}

static void unlock_callbacks(ULONG64 state)
{
    __atomic_store_n(&g_changing, 0, __ATOMIC_RELEASE);
    KiRestoreInterrupts(state);
}

BOOLEAN NTAPI KeRegisterBugCheckCallback(BUGCHECK_RECORD *record, BUGCHECK_CALLBACK routine,
                                         PVOID buffer, ULONG length, PUCHAR component)
{
    if (!record || !routine)
        return FALSE;
    ULONG64 lock = lock_callbacks();
    BOOLEAN add = !g_sealed && record->State == 0;
    for (PLIST_ENTRY e = g_callbacks.Flink; add && e != &g_callbacks; e = e->Flink)
        add = e != &record->Entry;
    if (add) {
        record->Routine = routine;
        record->Buffer = buffer;
        record->Length = length;
        record->Component = component;
        record->Checksum = (ULONG_PTR)routine + (ULONG_PTR)buffer + length + (ULONG_PTR)component;
        record->State = 1;
        InsertHeadList(&g_callbacks, &record->Entry);
    }
    unlock_callbacks(lock);
    return add;
}

BOOLEAN NTAPI KeDeregisterBugCheckCallback(BUGCHECK_RECORD *record)
{
    ULONG64 lock = lock_callbacks();
    BOOLEAN removed = FALSE;
    for (PLIST_ENTRY e = g_callbacks.Flink; !g_sealed && e != &g_callbacks; e = e->Flink) {
        if (e == (PLIST_ENTRY)record) {
            RemoveEntryList(e);
            record->State = 0;
            removed = TRUE;
            break;
        }
    }
    unlock_callbacks(lock);
    return removed;
}

void KiRunBugCheckCallbacks(void)
{
    LONG free = 0;
    if (!__atomic_compare_exchange_n(&g_changing, &free, 1, FALSE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
    g_sealed = TRUE;
    __atomic_store_n(&g_changing, 0, __ATOMIC_RELEASE);
    KeGetPcr()->Irql = HIGH_LEVEL;
    for (PLIST_ENTRY e = g_callbacks.Flink; e != &g_callbacks; e = e->Flink) {
        BUGCHECK_RECORD *r = CONTAINING_RECORD(e, BUGCHECK_RECORD, Entry);
        if (r->State != 1 || r->Checksum != (ULONG_PTR)r->Routine + (ULONG_PTR)r->Buffer + r->Length + (ULONG_PTR)r->Component)
            continue;
        r->State = 2;
        r->Routine(r->Buffer, r->Length);
        r->State = 3;
    }
}
