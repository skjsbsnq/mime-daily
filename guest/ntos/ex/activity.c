#include "../ntos.h"

enum { EVENT_ACTIVITY_CTRL_GET_ID = 1, EVENT_ACTIVITY_CTRL_SET_ID, EVENT_ACTIVITY_CTRL_CREATE_ID,
       EVENT_ACTIVITY_CTRL_GET_SET_ID, EVENT_ACTIVITY_CTRL_CREATE_SET_ID };
#define TEB32_ACTIVITY_ID 0xf50
static LONG64 g_activity_seed, g_activity_count;

/* an id no other activity has: a seed of the boot in the first half, a count in the second. */
static void create_activity(GUID *id)
{
    LONG64 seed = __atomic_load_n(&g_activity_seed, __ATOMIC_ACQUIRE);
    if (!seed) {
        LARGE_INTEGER now;
        KeQuerySystemTime(&now);
        LONG64 candidate = (LONG64)((ULONG64)now.QuadPart ^ ((ULONG64)KeQueryPerformanceCounter(nullptr).QuadPart << 17));
        if (__atomic_compare_exchange_n(&g_activity_seed, &seed, candidate | 1, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            seed = candidate | 1;
    }
    LONG64 count = __atomic_add_fetch(&g_activity_count, 1, __ATOMIC_ACQ_REL);
    memcpy(id, &seed, 8);
    memcpy(id->Data4, &count, 8);
}

/*
 * the activity id of the calling thread, in its teb, or the 32-bit one of a wow64 thread. a system thread and one
 * attached to another process have none to give.
 */
NTSTATUS NTAPI EtwActivityIdControl(ULONG code, GUID *id)
{
    if (!id || code < 1 || code > 5)
        return STATUS_INVALID_PARAMETER;
    if (code == EVENT_ACTIVITY_CTRL_CREATE_ID) {
        create_activity(id);
        return STATUS_SUCCESS;
    }
    PKTHREAD t = KiCurrentThread();
    if (!t->Teb || t->ApcStateProcess != t->Process)
        return STATUS_NOT_SUPPORTED;
    if (KiCurrentIrql() > APC_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    GUID *slot = PspIsWow64Process((PEPROCESS)t->Process) && t->Teb32
                     ? (GUID *)((PUCHAR)t->Teb32 + TEB32_ACTIVITY_ID)
                     : &t->Teb->ActivityId;
    GUID current, next;
    NTSTATUS status = MimeCopyFromUser(&current, slot, sizeof(current));
    if (!NT_SUCCESS(status))
        return status;
    switch (code) {
    case EVENT_ACTIVITY_CTRL_GET_ID:
        *id = current;
        return STATUS_SUCCESS;
    case EVENT_ACTIVITY_CTRL_SET_ID:
        return MimeCopyToUser(slot, id, sizeof(GUID));
    case EVENT_ACTIVITY_CTRL_GET_SET_ID:
        status = MimeCopyToUser(slot, id, sizeof(GUID));
        if (NT_SUCCESS(status))
            *id = current;
        return status;
    case EVENT_ACTIVITY_CTRL_CREATE_SET_ID:
        create_activity(&next);
        status = MimeCopyToUser(slot, &next, sizeof(GUID));
        if (NT_SUCCESS(status))
            *id = current;
        return status;
    default:
        return STATUS_INVALID_PARAMETER;
    }
}
