#include "../ntos.h"
#include <mime/ntse.h>

/*
 * server silos. mime runs no server silo, so every thread and process is in the host silo, which drivers name with a
 * NULL silo. the host silo still keeps the per silo storage drivers use: slots, allocated once for the whole system,
 * that each hold a context object, referenced while a caller looks at it, permanent once made so.
 */
#define STATUS_NOT_FOUND_ ((NTSTATUS)0xC0000225L)
#define STATUS_NOT_SUPPORTED_ ((NTSTATUS)0xC00000BBL)
#define STATUS_OBJECT_NAME_EXISTS_ ((NTSTATUS)0xC0000035L)
#define STATUS_NOT_A_SILO_ ((NTSTATUS)0xC0000509L)
#define SILO_SLOTS (32 + 256)
#define SILO_TAG KI_TAG('S', 'i', 'l', 'o')

typedef struct _SILO_CONTEXT {
    volatile LONG References;
    SILO_CONTEXT_CLEANUP_CALLBACK Cleanup;
    alignas(16) UCHAR Data[]; /* what the driver sees. */
} SILO_CONTEXT;

/* a slot holds a context's data address, its low bit set when the context is permanent. */
static ULONG_PTR g_slots[SILO_SLOTS];
static UCHAR g_slot_used[SILO_SLOTS];
static KSPIN_LOCK g_lock;

static SILO_CONTEXT *context_of(PVOID data)
{
    return CONTAINING_RECORD(data, SILO_CONTEXT, Data);
}

PESILO NTAPI PsGetHostSilo(void)
{
    return nullptr;
}

BOOLEAN NTAPI PsIsHostSilo(PESILO silo)
{
    return silo == nullptr;
}

NTSTATUS NTAPI PsAllocSiloContextSlot(ULONG_PTR reserved, PULONG slot)
{
    if (reserved || !slot)
        return STATUS_INVALID_PARAMETER;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    for (ULONG i = 0; i < SILO_SLOTS; i++)
        if (!g_slot_used[i]) {
            g_slot_used[i] = 1;
            KeReleaseSpinLock(&g_lock, irql);
            *slot = i;
            return STATUS_SUCCESS;
        }
    KeReleaseSpinLock(&g_lock, irql);
    return STATUS_INSUFFICIENT_RESOURCES;
}

NTSTATUS NTAPI PsFreeSiloContextSlot(ULONG slot)
{
    if (slot >= SILO_SLOTS)
        return STATUS_INVALID_PARAMETER;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    NTSTATUS status = STATUS_SUCCESS;
    if (!g_slot_used[slot])
        status = STATUS_INVALID_PARAMETER;
    else if (g_slots[slot])
        status = STATUS_INVALID_DEVICE_STATE;
    else
        g_slot_used[slot] = 0;
    KeReleaseSpinLock(&g_lock, irql);
    return status;
}

/* Slot lookup takes references at DISPATCH_LEVEL, so context headers stay resident. */
NTSTATUS NTAPI PsCreateSiloContext(PESILO silo, ULONG size, POOL_TYPE type, SILO_CONTEXT_CLEANUP_CALLBACK cleanup,
                                   PVOID *context)
{
    if (!context)
        return STATUS_INVALID_PARAMETER;
    *context = nullptr;
    if (silo)
        return STATUS_NOT_A_SILO_;
    if (type != PagedPool && type != NonPagedPoolNx)
        return STATUS_INVALID_PARAMETER;
    SILO_CONTEXT *c = ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                      sizeof(*c) + size, SILO_TAG);
    if (!c)
        return STATUS_INSUFFICIENT_RESOURCES;
    c->References = 1;
    c->Cleanup = cleanup;
    *context = c->Data;
    return STATUS_SUCCESS;
}

void NTAPI PsReferenceSiloContext(PVOID context)
{
    __atomic_add_fetch(&context_of(context)->References, 1, __ATOMIC_ACQ_REL);
}

void NTAPI PsDereferenceSiloContext(PVOID context)
{
    SILO_CONTEXT *c = context_of(context);
    if (__atomic_sub_fetch(&c->References, 1, __ATOMIC_ACQ_REL))
        return;
    if (c->Cleanup)
        c->Cleanup(context);
    ExFreePoolWithTag(c, SILO_TAG);
}

static NTSTATUS insert(ULONG slot, PVOID context, BOOLEAN permanent)
{
    if (slot >= SILO_SLOTS || !context)
        return STATUS_INVALID_PARAMETER;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    if (!g_slot_used[slot]) {
        KeReleaseSpinLock(&g_lock, irql);
        return STATUS_INVALID_PARAMETER;
    }
    if (g_slots[slot]) {
        KeReleaseSpinLock(&g_lock, irql);
        return STATUS_OBJECT_NAME_EXISTS_;
    }
    PsReferenceSiloContext(context);
    g_slots[slot] = (ULONG_PTR)context | permanent;
    KeReleaseSpinLock(&g_lock, irql);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI PsInsertSiloContext(PESILO silo, ULONG slot, PVOID context)
{
    return silo ? STATUS_NOT_A_SILO_ : insert(slot, context, FALSE);
}

NTSTATUS NTAPI PsInsertPermanentSiloContext(PESILO silo, ULONG slot, PVOID context)
{
    return silo ? STATUS_NOT_A_SILO_ : insert(slot, context, TRUE);
}

NTSTATUS NTAPI PsGetSiloContext(PESILO silo, ULONG slot, PVOID *context)
{
    if (!context)
        return STATUS_INVALID_PARAMETER;
    *context = nullptr;
    if (silo)
        return STATUS_NOT_A_SILO_;
    if (slot >= SILO_SLOTS)
        return STATUS_INVALID_PARAMETER;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    PVOID c = (PVOID)(g_slots[slot] & ~(ULONG_PTR)1);
    if (c)
        PsReferenceSiloContext(c);
    KeReleaseSpinLock(&g_lock, irql);
    *context = c;
    return c ? STATUS_SUCCESS : STATUS_NOT_FOUND_;
}

/* without a reference, which only a permanent context may be looked at with. */
NTSTATUS NTAPI PsGetPermanentSiloContext(PESILO silo, ULONG slot, PVOID *context)
{
    if (!context)
        return STATUS_INVALID_PARAMETER;
    *context = nullptr;
    if (silo)
        return STATUS_NOT_A_SILO_;
    if (slot >= SILO_SLOTS)
        return STATUS_INVALID_PARAMETER;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    ULONG_PTR value = g_slots[slot];
    KeReleaseSpinLock(&g_lock, irql);
    if (!(value & ~(ULONG_PTR)1))
        return STATUS_NOT_FOUND_;
    if (!(value & 1))
        return STATUS_NOT_SUPPORTED_;
    *context = (PVOID)(value & ~(ULONG_PTR)1);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI PsMakeSiloContextPermanent(PESILO silo, ULONG slot)
{
    if (silo)
        return STATUS_NOT_A_SILO_;
    if (slot >= SILO_SLOTS)
        return STATUS_INVALID_PARAMETER;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    NTSTATUS status = g_slots[slot] ? STATUS_SUCCESS : STATUS_NOT_FOUND_;
    g_slots[slot] |= g_slots[slot] ? 1 : 0;
    KeReleaseSpinLock(&g_lock, irql);
    return status;
}

/* a permanent context stays; the removed one is handed back with the slot's reference. */
NTSTATUS NTAPI PsRemoveSiloContext(PESILO silo, ULONG slot, PVOID *removed)
{
    if (silo)
        return STATUS_NOT_A_SILO_;
    if (slot >= SILO_SLOTS)
        return STATUS_INVALID_PARAMETER;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    ULONG_PTR value = g_slots[slot];
    NTSTATUS status = !value ? STATUS_NOT_FOUND_ : (value & 1) ? STATUS_NOT_SUPPORTED_ : STATUS_SUCCESS;
    if (NT_SUCCESS(status))
        g_slots[slot] = 0;
    KeReleaseSpinLock(&g_lock, irql);
    if (!NT_SUCCESS(status))
        return status;
    if (removed)
        *removed = (PVOID)value;
    else
        PsDereferenceSiloContext((PVOID)value);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI PsReplaceSiloContext(PESILO silo, ULONG slot, PVOID context, PVOID *old)
{
    if (silo)
        return STATUS_NOT_A_SILO_;
    if (slot >= SILO_SLOTS || !context)
        return STATUS_INVALID_PARAMETER;
    PsReferenceSiloContext(context);
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    ULONG_PTR value = g_slots[slot];
    if (!g_slot_used[slot] || (value & 1)) {
        KeReleaseSpinLock(&g_lock, irql);
        PsDereferenceSiloContext(context);
        return value & 1 ? STATUS_NOT_SUPPORTED_ : STATUS_INVALID_PARAMETER;
    }
    g_slots[slot] = (ULONG_PTR)context;
    KeReleaseSpinLock(&g_lock, irql);
    if (old)
        *old = (PVOID)value;
    else if (value)
        PsDereferenceSiloContext((PVOID)value);
    return STATUS_SUCCESS;
}
