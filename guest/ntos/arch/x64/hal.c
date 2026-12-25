/* x64 hal: port hypercalls, the tsc, the local apic and its tsc deadline timer. */
#include "../../ntos.h"

/* rax = number, rdi rsi rdx r10 r8 r9 = arguments; rax = status, rdx = value. */
ULONG64 HalHypercall(ULONG64 nr, ULONG64 a1, ULONG64 a2, ULONG64 a3, ULONG64 a4, ULONG64 a5, ULONG64 a6,
                     PULONG64 value)
{
    register ULONG64 r10 __asm__("r10") = a4;
    register ULONG64 r8 __asm__("r8") = a5;
    register ULONG64 r9 __asm__("r9") = a6;
    ULONG64 rdx = a3;
    ULONG64 number = nr;
    BOOLEAN count = KiProfileStats && number < 64;
    ULONG64 start = count ? HalReadCounter() : 0;
    if (nr == MIME_HC_VK_KICK) {
        /* its own port: the host's kernel wakes the thread and the processor never leaves it. */
        __asm__ volatile("outl %%eax, %[port]" : : "a"((ULONG)a1), [port] "i"(MIME_VK_KICK_PORT) : "memory");
        nr = MIME_HC_STATUS_OK;
    } else if (nr == MIME_HC_GPU_KICK) {
        __asm__ volatile("outl %%eax, %[port]" : : "a"((ULONG)a1), [port] "i"(MIME_GPU_KICK_PORT) : "memory");
        nr = MIME_HC_STATUS_OK;
    } else {
        __asm__ volatile("outb %%al, %[port]"
                         : "+a"(nr), "+d"(rdx)
                         : [port] "i"(MIME_HC_PORT), "D"(a1), "S"(a2), "r"(r10), "r"(r8), "r"(r9)
                         : "memory");
    }
    if (count) {
        /* racy without the lock, good enough for statistics. */
        ULONG64 took = HalReadCounter() - start;
        HalHypercallCalls[number]++;
        HalHypercallTicks[number] += took;
        if (KiKernelLock[KI_LOCK_OWNER] == KeGetCurrentPrcb()->Number)
            HalHypercallLockedTicks[number] += took;
        if (took > HalHypercallLongest[number])
            HalHypercallLongest[number] = took;
    }
    if (value)
        *value = rdx;
    return nr;
}

ULONG64 HalPhysicalOf(const void *va)
{
    ULONG_PTR v = (ULONG_PTR)va;
    if (v >= MIME_KVA_PHYSMAP && v < MIME_KVA_PHYSMAP + HalBootInfo->ram_base + HalBootInfo->ram_size)
        return v - MIME_KVA_PHYSMAP;
    if (v >= HalBootInfo->kernel_virt && v < HalBootInfo->kernel_virt + HalBootInfo->kernel_size)
        return HalBootInfo->kernel_phys + (v - HalBootInfo->kernel_virt);
    ULONG64 *table = (ULONG64 *)HalPhysmap(KiReadCr3() & MM_PTE_ADDR_MASK);
    for (int level = 0; level < 4; level++) {
        int shift = 39 - 9 * level;
        ULONG64 e = table[(v >> shift) & 0x1FF];
        if (!(e & MM_PTE_VALID))
            return 0;
        if (!MI_PTE_IS_TABLE(e, level))
            return (e & MM_PTE_ADDR_MASK & ~((1ull << shift) - 1)) | (v & ((1ull << shift) - 1));
        table = (ULONG64 *)HalPhysmap(e & MM_PTE_ADDR_MASK);
    }
    return 0;
}

ULONG64 HalReadCounter(void)
{
    ULONG lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (ULONG64)hi << 32 | lo;
}

static UCHAR g_tsc_deadline;
static void apic_write(ULONG msr, ULONG value);

void HalArmTimer(ULONG64 deadline)
{
    if (__atomic_load_n(&g_tsc_deadline, __ATOMIC_RELAXED)) {
        /* zero disarms the timer, a deadline already past fires at once. */
        KiWriteMsr(MSR_TSC_DEADLINE, deadline ? deadline : 1);
        return;
    }
    ULONG64 now = HalReadCounter();
    ULONG64 ticks = 1;
    if (deadline > now) {
        ULONG64 hns = HalCounterToHns(deadline - now);
        if (hns > 0xFFFFFFFFull * 4 / 25)
            ticks = 0xFFFFFFFFull;
        else {
            ticks = (hns * 25 + 3) / 4; /* 100 ns / 16 ns per tick (TDCR divide by 16 on 1 GHz APIC bus). */
            if (!ticks)
                ticks = 1;
        }
    }
    apic_write(MSR_X2APIC_TMICT, (ULONG)ticks);
}

void HalDisarmTimer(void)
{
    if (__atomic_load_n(&g_tsc_deadline, __ATOMIC_RELAXED))
        KiWriteMsr(MSR_TSC_DEADLINE, 0);
    else
        apic_write(MSR_X2APIC_TMICT, 0);
}

/*
 * the local apic is in xapic mode and its registers are memory. the host leaves a processor so when its hardware
 * runs those reads and writes in the guest and exits on the msrs of x2apic mode, see setup_vcpu in host/linux/kvm.c.
 */
UCHAR HalApicMemory;

#define APIC_REGISTER(msr) (*(volatile ULONG *)(MIME_KVA_PHYSMAP + MIME_APIC_BASE + (((msr) - 0x800) << 4)))
#define APIC_ICR_HIGH 0x831

static void apic_write(ULONG msr, ULONG value)
{
    if (HalApicMemory)
        APIC_REGISTER(msr) = value;
    else
        KiWriteMsr(msr, value);
}

static ULONG processor_apic_id(ULONG processor)
{
    PKPCR pcr = CONTAINING_RECORD(KiProcessorBlock[processor], KPCR, Prcb);
    return pcr->ApicId;
}

static void send_ipi(ULONG processor, ULONG vector)
{
    ULONG id = processor_apic_id(processor);
    if (!HalApicMemory) {
        KiWriteMsr(MSR_X2APIC_ICR, (ULONG64)id << 32 | vector);
        return;
    }
    /* the destination and the command are two registers: an interrupt sending its own between them changes the first. */
    ULONG64 flags = KiDisableInterrupts();
    APIC_REGISTER(APIC_ICR_HIGH) = id << 24;
    APIC_REGISTER(MSR_X2APIC_ICR) = vector;
    KiRestoreInterrupts(flags);
}

void HalSendIpi(ULONG processor)
{
    send_ipi(processor, KI_VECTOR_IPI);
}

static void send_cluster(ULONG cluster, ULONG bits, ULONG vector)
{
    /* KVM handles a single physical destination on its fast path. */
    if (!(bits & (bits - 1))) {
        ULONG id = cluster << 4 | (ULONG)__builtin_ctz(bits);
        KiWriteMsr(MSR_X2APIC_ICR, (ULONG64)id << 32 | vector);
    } else {
        ULONG dest = cluster << 16 | bits;
        KiWriteMsr(MSR_X2APIC_ICR, (ULONG64)dest << 32 | (1u << 11) | vector);
    }
}

/*
 * logical destination mode reaches the sixteen processors of a cluster in one
 * write, instead of one host exit per processor. a single processor is named
 * by its actual apic id: kvm handles only that form on its short exit path.
 */
static void send_mask(ULONG64 mask, ULONG vector)
{
    /* a write per processor here: only one for a processor that sleeps exits to the host. */
    if (HalApicMemory) {
        for (; mask; mask &= mask - 1)
            send_ipi((ULONG)__builtin_ctzll(mask), vector);
        return;
    }
    /* SMT can leave gaps in the APIC IDs within a logical cluster. */
    ULONG cluster = 0, bits = 0;
    for (; mask; mask &= mask - 1) {
        ULONG id = processor_apic_id((ULONG)__builtin_ctzll(mask));
        if (bits && cluster != id >> 4) {
            send_cluster(cluster, bits, vector);
            bits = 0;
        }
        cluster = id >> 4;
        bits |= 1u << (id & 15);
    }
    if (bits)
        send_cluster(cluster, bits, vector);
}

void HalSendIpiMask(ULONG64 mask)
{
    send_mask(mask, KI_VECTOR_IPI);
}

/* see KiFlushIpi. */
void HalSendFlushIpi(ULONG64 mask)
{
    send_mask(mask, KI_VECTOR_FLUSH);
}

/* exported to drivers. the kernel's own interrupts are ended in KiTrapCommon. */
void HalEndOfInterrupt(ULONG vector)
{
    apic_write(MSR_X2APIC_EOI, 0);
}

/* the mode the host left the local apic in, with tsc deadline when the processor has it or one-shot otherwise. */
void HalInitializeProcessor(void)
{
    KiPrepareHypervisor();
    HalApicMemory = !(KiReadMsr(MSR_APIC_BASE) & (1ull << 10));
    KeGetPcr()->ApicId = HalApicMemory ? APIC_REGISTER(MSR_X2APIC_ID) >> 24 : (ULONG)KiReadMsr(MSR_X2APIC_ID);
    apic_write(MSR_X2APIC_TPR, 0);
    apic_write(MSR_X2APIC_SVR, 0x100 | KI_VECTOR_SPURIOUS);
    ULONG regs[4];
    KiCpuid(1, 0, regs);
    BOOLEAN deadline = (regs[2] & (1u << 24)) != 0;
    __atomic_store_n(&g_tsc_deadline, deadline, __ATOMIC_RELAXED);
    if (deadline) {
        apic_write(MSR_X2APIC_LVT_TIMER, (2u << 17) | KI_VECTOR_CLOCK);
        KiWriteMsr(MSR_TSC_DEADLINE, 0);
    } else {
        apic_write(MSR_X2APIC_TDCR, 0x3); /* divide by 16 -> 16 ns per KVM APIC bus tick. */
        apic_write(MSR_X2APIC_LVT_TIMER, KI_VECTOR_CLOCK);
        apic_write(MSR_X2APIC_TMICT, 0);
    }
    /* user mode reads its processor number with rdtscp or rdpid, as on windows. */
    ULONG max_leaf[4] = {};
    KiCpuid(0, 0, max_leaf);
    BOOLEAN has_tsc_aux = FALSE;
    if (max_leaf[0] >= 7u) {
        ULONG leaf7[4] = {};
        KiCpuid(7, 0, leaf7);
        if (leaf7[2] & (1u << 22))
            has_tsc_aux = TRUE;
    }
    if (!has_tsc_aux) {
        ULONG ext0[4] = {};
        KiCpuid(0x80000000u, 0, ext0);
        if (ext0[0] >= 0x80000001u) {
            ULONG ext1[4] = {};
            KiCpuid(0x80000001u, 0, ext1);
            if (ext1[3] & (1u << 27))
                has_tsc_aux = TRUE;
        }
    }
    if (has_tsc_aux)
        KiWriteMsr(MSR_TSC_AUX, KeGetCurrentPrcb()->Number);
}

void HalInitializeArch(void)
{
    HalInitializeProcessor();
}
