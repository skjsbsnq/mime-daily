#include "../ntos.h"

/* Publish hardware identifiers only after the local HAL has finished startup. */
static ULONG64 g_started;
#ifdef __x86_64__
static ULONG g_apic[MAXIMUM_PROCESSORS];
#endif

void HalMarkProcessorStarted(void)
{
    ULONG number = KeGetCurrentPrcb()->Number;
#ifdef __x86_64__
    g_apic[number] = KeGetPcr()->ApicId;
#endif
    __atomic_fetch_or(&g_started, 1ull << number, __ATOMIC_RELEASE);
}

BOOLEAN NTAPI HalAllProcessorsStarted(void)
{
    ULONG count = HalBootInfo->cpu_count;
    if (count > MAXIMUM_PROCESSORS)
        count = MAXIMUM_PROCESSORS;
    ULONG64 mask = count == 64 ? ~0ull : (1ull << count) - 1;
    return count && (__atomic_load_n(&g_started, __ATOMIC_ACQUIRE) & mask) == mask;
}

#ifdef __x86_64__
NTSTATUS NTAPI HalGetProcessorIdByNtNumber(ULONG number, PULONG id)
{
    if (number >= KeNumberProcessors)
        return STATUS_INVALID_PARAMETER;
    if (!(__atomic_load_n(&g_started, __ATOMIC_ACQUIRE) & (1ull << number)))
        return STATUS_DEVICE_NOT_READY;
    *id = g_apic[number];
    return STATUS_SUCCESS;
}
#endif


BOOLEAN NTAPI HalIsHyperThreadingEnabled(void)
{
    return KiProcessorSmtBits() != 0 && KeNumberProcessors > 1;
}

/* no processor is added to a running machine, so the most there can be are those there are. */
ULONG NTAPI HalQueryMaximumProcessorCount(void)
{
    return KeNumberProcessors;
}

/* No VP has a scheduler assist page or a hardware-error notification channel. */
BOOLEAN NTAPI HvlIsSchedulerAssistAvailable(void)
{
    return FALSE;
}

NTSTATUS NTAPI HvlRegisterWheaErrorNotification(PVOID callback)
{
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS NTAPI HvlUnregisterWheaErrorNotification(PVOID callback)
{
    return STATUS_UNSUCCESSFUL;
}
