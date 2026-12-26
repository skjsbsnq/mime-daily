/*
 * x64 threads and contexts: descriptor tables, syscall msrs, extended state,
 * switch and user entry frames, CONTEXT conversion.
 */
#include "../../ntos.h"

void KiSwapContextInternal(ULONG64 *old_sp, ULONG64 new_sp, PVOID old_xsave, PVOID new_xsave);
void KiSystemCall64(void);
void KiSystemCall32(void);
extern UCHAR KiIsrBase[];
extern UCHAR KiFlushIpi[];

ULONG KiXsaveSize;
ULONG64 KiXsaveMask;

static ULONG64 g_idt[512];
static DECLSPEC_ALIGN(16) UCHAR g_fault_stacks[MAXIMUM_PROCESSORS][8192];

/* IST1 is the only alternate stack selected by the x64 IDT. */
BOOLEAN KiFaultStackBounds(ULONG_PTR address, ULONG_PTR *top)
{
    UCHAR *stack = g_fault_stacks[KeGetCurrentPrcb()->Number];
    *top = (ULONG_PTR)stack + sizeof(g_fault_stacks[0]);
    return address >= (ULONG_PTR)stack && address < *top;
}

#define CR4_PGE (1ull << 7)
#define CR4_OSFXSR (1ull << 9)
#define CR4_OSXMMEXCPT (1ull << 10)
#define CR4_FSGSBASE (1ull << 16)
#define CR4_OSXSAVE (1ull << 18)
#define CR4_SMEP (1ull << 20)

/* the legacy area of the user extended state, as in XSAVE_FORMAT. */
#define XSAVE_HEADER 512
#define XSAVE_LEGACY_MXCSR 24

void KiSwitchAddressSpace(PKPROCESS process)
{
    ULONG64 state = KiDisableInterrupts();
    PKPRCB prcb = KeGetCurrentPrcb();
    ULONG64 dtb = process->DirectoryTableBase;
    ULONG asid = (ULONG)process->Asid;
    if (prcb->ActiveCr3 == dtb && prcb->ActiveAsid == asid) {
        KiRestoreInterrupts(state);
        return;
    }
    __atomic_store_n(&prcb->ActiveAsid, asid, __ATOMIC_SEQ_CST);
    if (KiReadCr3() == dtb) {
        __atomic_store_n(&prcb->ActiveCr3, dtb, __ATOMIC_SEQ_CST);
        KiRestoreInterrupts(state);
        return;
    }
    /* a root without the kernel's half leaves the next fault nowhere to go and the processor resets: stop before. */
    ULONG kernel = (MIME_KVA_KERNEL >> 39) & 0x1FF;
    if (((ULONG64 *)HalPhysmap(dtb))[kernel] != MiKernelRoot()[kernel])
        KeBugCheckEx(0x0000001A, dtb, (ULONG_PTR)process,
                     (ULONG_PTR)__builtin_return_address(0), 0); /* MEMORY_MANAGEMENT */
    KiWriteCr3(dtb);
    __atomic_store_n(&prcb->ActiveCr3, dtb, __ATOMIC_SEQ_CST);
    KiRestoreInterrupts(state);
}

/* the base of fs, read and written without a serializing msr write where fsgsbase is allowed. */
static BOOLEAN g_fsgsbase;

static void set_fs_base(ULONG64 base)
{
    if (g_fsgsbase) {
        ULONG64 now;
        __asm__ volatile("rdfsbase %0" : "=r"(now));
        if (now != base)
            __asm__ volatile("wrfsbase %0" ::"r"(base));
    } else {
        KiWriteMsr(MSR_FS_BASE, base);
    }
}

static void set_kernel_gs_base(ULONG64 base)
{
    if (g_fsgsbase) {
        /* KiSwapContext runs with interrupts disabled; swapgs/wrgsbase/swapgs avoids serializing wrmsr. */
        __asm__ volatile("swapgs\n\t"
                         "wrgsbase %0\n\t"
                         "swapgs"
                         :
                         : "r"(base)
                         : "memory");
    } else {
        KiWriteMsr(MSR_KERNEL_GS_BASE, base);
    }
}

/* in 32-bit code, fs of a wow64 thread points at its 32-bit teb. */
static void set_teb32(ULONG_PTR teb32)
{
    ULONG64 *entry = &KeGetPcr()->GdtBase[KGDT64_R3_CMTEB / 8];
    ULONG64 value = (*entry & ~(0xFFFFFFull << 16 | 0xFFull << 56)) | (teb32 & 0xFFFFFF) << 16 | ((teb32 >> 24) & 0xFF) << 56;
    if (*entry != value)
        *entry = value;
    set_fs_base(teb32);
}

/* dr7: the enables of the four breakpoints and their conditions and lengths, never general detect. */
#define DR7_USER_MASK 0xFFFF00FFull

static void load_debug(PKTHREAD thread)
{
    ULONG64 dr7 = thread->UserDr7 & 0xFF ? thread->UserDr7 : 0;
    __asm__ volatile("mov %0, %%dr7" ::"r"(0ull));
    if (dr7) {
        __asm__ volatile("mov %0, %%dr0" ::"r"(thread->UserDr[0]));
        __asm__ volatile("mov %0, %%dr1" ::"r"(thread->UserDr[1]));
        __asm__ volatile("mov %0, %%dr2" ::"r"(thread->UserDr[2]));
        __asm__ volatile("mov %0, %%dr3" ::"r"(thread->UserDr[3]));
        __asm__ volatile("mov %0, %%dr7" ::"r"(dr7));
    }
}

/*
 * like windows, a context's breakpoints name user addresses only, others become 0, and dr7 keeps what user mode may
 * use. the thread loads them when it runs, at once when it is the caller.
 */
void KiSetThreadDebug(PKTHREAD thread, const CONTEXT *ctx)
{
    const ULONG64 dr[4] = {ctx->Dr0, ctx->Dr1, ctx->Dr2, ctx->Dr3};
    for (int i = 0; i < 4; i++)
        thread->UserDr[i] = dr[i] <= MIME_USER_ADDRESS_LIMIT ? dr[i] : 0;
    thread->UserDr6 = ctx->Dr6;
    thread->UserDr7 = ctx->Dr7 & DR7_USER_MASK;
    if (thread == KiCurrentThread())
        load_debug(thread);
}

void KiGetThreadDebug(PKTHREAD thread, CONTEXT *ctx)
{
    ctx->Dr0 = thread->UserDr[0];
    ctx->Dr1 = thread->UserDr[1];
    ctx->Dr2 = thread->UserDr[2];
    ctx->Dr3 = thread->UserDr[3];
    ctx->Dr6 = thread->UserDr6;
    ctx->Dr7 = thread->UserDr7;
}

void KiSwapContext(PKTHREAD old, PKTHREAD next)
{
    /* the processor holds the breakpoints of the thread that runs, and none for threads without. */
    if ((next->UserDr7 & 0xFF) || (old->UserDr7 & 0xFF))
        load_debug(next);
    /* in user mode gs is the teb, swapped in at each return there. */
    if (next->Teb)
        set_kernel_gs_base((ULONG64)next->Teb);
    if (next->Teb32)
        set_teb32((ULONG_PTR)next->Teb32);
    else
        set_fs_base(0); /* 64-bit windows keeps the teb in gs and leaves fs zero. */
    KiSwapContextInternal(&old->KernelSp, next->KernelSp, old->XSaveArea, next->XSaveArea);
}

/*
 * an idle processor, which has no kernel lock, watches its work flags for a while. a waker that sees it
 * watching, see KiRequestDispatch, skips the interrupt, which would cost both sides exits to the host.
 * only then does it halt, and a halted processor is interrupted.
 *
 * how long it watches follows how its halts end, as linux's haltpoll governor does: see KiIdleHaltEnded.
 *
 * where the host lets mwaitx run in the guest the processor spins for the shortest watch only and sleeps in
 * mwaitx for the rest of it. a write of the line its flags are in wakes it in half a microsecond with no exit
 * on either side, and the timer of mwaitx ends the watch. the core is left to its other thread meanwhile, so
 * the watch may last five times longer.
 *
 * hlt ends only on an interrupt taken with interrupts enabled. the clock and a request from another processor
 * work under the dispatcher lock alone. any other interrupt finds IdleSleeping and takes the kernel lock first,
 * see KiTrapCommon, and the processor holds it after. none of them delivers dpcs or switches threads here, see
 * IdleWaiting: the idle loop does, once the wait is over.
 */
static ULONG64 g_idle_poll_shortest, g_idle_poll_longest;

/*
 * pause leaves the core to the other thread of it. the host counts the pauses that follow each other within
 * 128 cycles and, at 3000, takes the processor for one waiting on a lock, and looks for its holder to run
 * instead. rows of them with a gap between never get there.
 */
#define KI_IDLE_PAUSE_ROW 64
#define KI_IDLE_PAUSE_GAP 512

FORCEINLINE BOOLEAN idle_work(PKPCR pcr, PKPRCB prcb)
{
    return !pcr->IdleSleeping || prcb->DispatchPending || prcb->DpcPending;
}

void KiIdleWait(void)
{
    PKPCR pcr = KeGetPcr();
    PKPRCB prcb = pcr->CurrentPrcb;
    BOOLEAN mwaitx = HalBootInfo->idle_mwaitx != 0;
    if (!prcb->IdlePoll) {
        g_idle_poll_shortest = HalBootInfo->timer_frequency / 80000; /* 12.5 microseconds */
        /* 200 microseconds of spinning, a millisecond of mwaitx. */
        g_idle_poll_longest = HalBootInfo->timer_frequency / (mwaitx ? 1000 : 5000);
        prcb->IdlePoll = g_idle_poll_shortest;
    }
    ULONG64 poll = (KiOptions & KI_OPT_NO_IDLE_SPIN) ? 0 : prcb->IdlePoll;
    pcr->IdleSleeping = 1;
    prcb->IdleWaiting = TRUE;
    if (poll)
        __atomic_store_n(&prcb->IdleState, KI_IDLE_POLLING, __ATOMIC_SEQ_CST);
    __asm__ volatile("sti" ::: "memory");
    ULONG64 since = HalReadCounter(), now = since;
    ULONG64 spin = mwaitx && poll > g_idle_poll_shortest ? g_idle_poll_shortest : poll;
    while (now - since < spin) {
        for (int i = 0; i < KI_IDLE_PAUSE_ROW && !idle_work(pcr, prcb); i++)
            __builtin_ia32_pause();
        ULONG64 gap = HalReadCounter();
        do
            now = HalReadCounter();
        while (now - gap < KI_IDLE_PAUSE_GAP && !idle_work(pcr, prcb));
        if (idle_work(pcr, prcb))
            break;
    }
    __asm__ volatile("cli" ::: "memory");
    /*
     * the monitor is armed before the flags are read, so a write between the two ends the mwaitx at once. a
     * pending interrupt ends it too, masked as it is, and is taken in the window after.
     */
    while (now - since < poll && !idle_work(pcr, prcb)) {
        __asm__ volatile("monitorx" ::"a"(&prcb->DispatchPending), "c"(0), "d"(0) : "memory");
        if (idle_work(pcr, prcb))
            break;
        __asm__ volatile("mwaitx" ::"a"(0), "b"((ULONG)(poll - (now - since))), "c"(3) : "memory");
        __asm__ volatile("sti; nop; cli" ::: "memory");
        now = HalReadCounter();
    }
    if (!idle_work(pcr, prcb)) {
        /* published before looking again, so a request that came meanwhile is seen or sends the interrupt. */
        __atomic_store_n(&prcb->IdleState, KI_IDLE_HALTED, __ATOMIC_SEQ_CST);
        if (!prcb->DispatchPending && !prcb->DpcPending) {
            prcb->HaltedSince = since;
            __asm__ volatile("sti; hlt; cli" ::: "memory");
            prcb->HaltedSince = 0;
        }
    } else if (pcr->IdleSleeping) {
        prcb->IdlePolls++;
    }
    __atomic_store_n(&prcb->IdleState, KI_IDLE_RUNNING, __ATOMIC_SEQ_CST);
    prcb->IdleWaiting = FALSE;
    pcr->IdleSleeping = 0;
}

/*
 * an interrupt ended a halt. it is told here and not after the hlt: the interrupt may switch away from the idle
 * thread, which then only goes on the next time the processor has nothing to run.
 *
 * a request from another processor that came within the longest watch would have been seen without the
 * interrupt, had the processor watched on, so it watches for twice as long next time. a wait longer than that is
 * not worth watching through, and halves it.
 */
void KiIdleHaltEnded(PKPRCB prcb, ULONG64 now, BOOLEAN by_request)
{
    ULONG64 waited = now - prcb->HaltedSince, poll = prcb->IdlePoll;
    prcb->HaltedSince = 0;
    prcb->IdleHalts++;
    if (waited > g_idle_poll_longest)
        poll /= 2;
    else if (by_request)
        poll *= 2;
    if (poll < g_idle_poll_shortest)
        poll = g_idle_poll_shortest;
    if (poll > g_idle_poll_longest)
        poll = g_idle_poll_longest;
    prcb->IdlePoll = poll;
}

/* x64 keeps instruction fetches coherent with stores. */
void KiFlushInstructionCache(void)
{
}

static void set_gate(ULONG vector, PVOID handler, ULONG dpl, ULONG ist)
{
    ULONG64 address = (ULONG64)handler;
    g_idt[vector * 2] = (address & 0xFFFF) | ((ULONG64)KGDT64_R0_CODE << 16) | ((ULONG64)ist << 32) |
                        ((ULONG64)(0x8E | dpl << 5) << 40) | ((address >> 16) & 0xFFFF) << 48;
    g_idt[vector * 2 + 1] = address >> 32;
}

static void initialize_idt(void)
{
    for (ULONG v = 0; v < 256; v++) {
        ULONG dpl = 0;
        /* int3, into, __fastfail, assertions, debug services and int 2e system calls come from user code. */
        if (v == 3 || v == 4 || v == 0x29 || v == 0x2C || v == 0x2D || v == 0x2E)
            dpl = 3;
        set_gate(v, KiIsrBase + v * 16, dpl, v == 8 || v == 2 || v == 18 ? 1 : 0);
    }
    set_gate(KI_VECTOR_FLUSH, KiFlushIpi, 0, 0);
}

static ULONG64 segment(ULONG64 access, ULONG64 flags)
{
    return 0xFFFFull | access << 40 | 0xFull << 48 | flags << 52;
}

/* the extended state saved for user threads: x87, sse, avx and avx-512. */
static void initialize_xsave(void)
{
    ULONG regs[4];
    KiCpuid(1, 0, regs);
    if (!(regs[2] & (1u << 26)))
        KeBugCheckEx(0x0000005D, 1, 0, 0, 0); /* UNSUPPORTED_PROCESSOR */
    KiCpuid(0xD, 0, regs);
    ULONG64 supported = (ULONG64)regs[3] << 32 | regs[0];
    KiXsaveMask = supported & (0x7 | 0xE0); /* x87, sse, avx, opmask and the zmm registers */
    __asm__ volatile("xsetbv" ::"c"(0), "a"((ULONG)KiXsaveMask), "d"((ULONG)(KiXsaveMask >> 32)));
    KiCpuid(0xD, 0, regs);
    KiXsaveSize = (regs[1] + 63) & ~63u;
}

void KiInitializeProcessorArch(void)
{
    PKPCR pcr = KeGetPcr();
    ULONG number = pcr->Prcb.Number;
    if (number == 0)
        initialize_idt();

    ULONG64 cr4;
    __asm__ volatile("movq %%cr4, %0" : "=r"(cr4));
    cr4 |= CR4_PGE | CR4_OSFXSR | CR4_OSXMMEXCPT | CR4_OSXSAVE;
    ULONG regs[4];
    KiCpuid(7, 0, regs);
    if (regs[1] & (1u << 7))
        cr4 |= CR4_SMEP;
    /* the processor feature is advertised to user mode, so rd/wrfsbase and rd/wrgsbase must be legal there. */
    if (regs[1] & (1u << 0)) {
        cr4 |= CR4_FSGSBASE;
        g_fsgsbase = TRUE;
    }
    __asm__ volatile("movq %0, %%cr4" ::"r"(cr4) : "memory");
    if (number == 0)
        initialize_xsave();
    else
        __asm__ volatile("xsetbv" ::"c"(0), "a"((ULONG)KiXsaveMask), "d"((ULONG)(KiXsaveMask >> 32)));

    /* the windows gdt layout: kernel code and data, 32-bit and 64-bit user code, user data, the tss. */
    ULONG64 *gdt = pcr->Gdt;
    memset(pcr->Gdt, 0, sizeof(pcr->Gdt));
    gdt[KGDT64_R0_CODE / 8] = segment(0x9B, 0x2);
    gdt[KGDT64_R0_DATA / 8] = segment(0x93, 0xC);
    gdt[KGDT64_R3_CMCODE / 8] = segment(0xFB, 0xC);
    gdt[KGDT64_R3_DATA / 8] = segment(0xF3, 0xC);
    gdt[KGDT64_R3_CODE / 8] = segment(0xFB, 0x2);
    gdt[KGDT64_R3_CMTEB / 8] = segment(0xF3, 0x4) & ~0xFFFFull; /* the 32-bit teb, base set per thread */
    gdt[KGDT64_R3_CMTEB / 8] |= 0xFFF;
    ULONG64 tss = (ULONG64)pcr->Tss;
    memset(pcr->Tss, 0, sizeof(pcr->Tss));
    *(ULONG64 *)(pcr->Tss + 0x24) = (ULONG64)(g_fault_stacks[number] + sizeof(g_fault_stacks[number])); /* ist1 */
    *(USHORT *)(pcr->Tss + 0x66) = sizeof(pcr->Tss); /* no i/o permission bitmap */
    gdt[KGDT64_SYS_TSS / 8] = (sizeof(pcr->Tss) - 1) | (tss & 0xFFFFFF) << 16 | 0x89ull << 40 |
                              ((tss >> 24) & 0xFF) << 56;
    gdt[KGDT64_SYS_TSS / 8 + 1] = tss >> 32;
    pcr->GdtBase = gdt;
    pcr->TssBase = pcr->Tss;
    pcr->IdtBase = g_idt;

    struct __attribute__((packed)) {
        USHORT limit;
        ULONG64 base;
    } gdtr = {sizeof(pcr->Gdt) - 1, (ULONG64)gdt}, idtr = {sizeof(g_idt) - 1, (ULONG64)g_idt};
    /* loading gs zeroes its base, so it is written back right after. */
    __asm__ volatile("lgdt %0\n\t"
                     "lidt %1\n\t"
                     "pushq %[cs]\n\t"
                     "leaq 1f(%%rip), %%rax\n\t"
                     "pushq %%rax\n\t"
                     "lretq\n"
                     "1:\n\t"
                     "movl %[ds], %%eax\n\t"
                     "movl %%eax, %%ss\n\t"
                     "movl %[udata], %%eax\n\t"
                     "movl %%eax, %%ds\n\t"
                     "movl %%eax, %%es\n\t"
                     "movl %%eax, %%gs\n\t"
                     "movl %[teb], %%eax\n\t"
                     "movl %%eax, %%fs\n\t"
                     "movl %[tr], %%eax\n\t"
                     "ltr %%ax"
                     :
                     : "m"(gdtr), "m"(idtr), [cs] "i"(KGDT64_R0_CODE), [ds] "i"(KGDT64_R0_DATA),
                       [udata] "i"(KGDT64_R3_DATA | RPL_USER), [teb] "i"(KGDT64_R3_CMTEB | RPL_USER),
                       [tr] "i"(KGDT64_SYS_TSS)
                     : "rax", "memory");
    KiWriteMsr(MSR_GS_BASE, (ULONG64)pcr);
    KiWriteMsr(MSR_KERNEL_GS_BASE, 0);

    /* syscall enters at KiSystemCall64 with interrupts, tracing, direction and alignment checks off. */
    KiWriteMsr(MSR_STAR, (ULONG64)((KGDT64_R3_CMCODE | RPL_USER) << 16 | KGDT64_R0_CODE) << 32);
    KiWriteMsr(MSR_LSTAR, (ULONG64)KiSystemCall64);
    KiWriteMsr(MSR_CSTAR, (ULONG64)KiSystemCall32);
    KiWriteMsr(MSR_FMASK, 0x47700);
    /* Both halves select WB, WC, UC-, UC. A 4 KiB device leaf sets only PWT. */
    MIME_STATIC_ASSERT(MI_PTE_SET_WRITE_COMBINE(0) == (1ull << 3), "WC must select PAT entry 1");
    KiWriteMsr(MSR_PAT, 0x0007010600070106ull);
    ULONG64 pat = KiReadMsr(MSR_PAT);
    if (((pat >> 8) & 0xff) != 1)
        KeBugCheckEx(0x0000005D, MSR_PAT, pat, 1, 0); /* UNSUPPORTED_PROCESSOR */
}

/*
 * a new thread's switch frame returns into KiThreadStartup. a user thread
 * keeps its extended state at the top of its kernel stack, above its trap frame.
 */
void KiInitializeSwitchFrame(PKTHREAD thread, PKSTART_ROUTINE routine, PVOID context)
{
    PUCHAR top = thread->InitialStack;
    if (!((PEPROCESS)thread->Process)->SystemProcess) {
        top = (PUCHAR)(((ULONG_PTR)top - KiXsaveSize) & ~(ULONG_PTR)63);
        memset(top, 0, KiXsaveSize);
        *(ULONG *)(top + XSAVE_LEGACY_MXCSR) = MXCSR_DEFAULT;
        *(USHORT *)top = 0x27F; /* the x87 control word windows starts threads with */
        thread->XSaveArea = top;
        thread->InitialStack = top;
    }
    PUCHAR trap = (PUCHAR)((ULONG_PTR)(top - KTRAP_FRAME_SIZE) & ~(ULONG_PTR)15);
    ULONG64 *frame = (ULONG64 *)(trap - KSWITCH_FRAME_SIZE - 8);
    memset(frame, 0, KSWITCH_FRAME_SIZE + 8);
    frame[0] = (ULONG64)routine;                       /* rbx */
    frame[3] = (ULONG64)context;                       /* rsi */
    frame[KSWITCH_RETURN / 8] = (ULONG64)KiThreadStartup;
    thread->KernelSp = (ULONG64)frame;
    thread->TrapFrame = (PKTRAP_FRAME)trap;
}

/* 32-bit code leaves the upper half of rsp undefined. */
static ULONG64 user_stack(const KTRAP_FRAME *frame)
{
    return frame->Cs == (KGDT64_R3_CMCODE | RPL_USER) ? (ULONG)frame->Rsp : frame->Rsp;
}

static void user_segments(PKTRAP_FRAME frame)
{
    frame->Cs = KGDT64_R3_CODE | RPL_USER;
    frame->Ss = KGDT64_R3_DATA | RPL_USER;
}

/* the code starts as if called on the caller's sp, with a return address slot pushed. */
void KiInitializeUserFrame(PKTRAP_FRAME frame, ULONG64 pc, ULONG64 sp, ULONG64 arg0, ULONG64 arg1, ULONG64 teb)
{
    memset(frame, 0, sizeof(*frame));
    frame->Rip = pc;
    frame->Rsp = sp - 8;
    frame->Rcx = arg0;
    frame->Rdx = arg1;
    frame->Rflags = EFLAGS_IF | 0x2;
    frame->MxCsr = MXCSR_DEFAULT;
    frame->Flags = KTRAP_FLAG_FP_SAVED; /* start with zeroed registers */
    frame->Vector = KTRAP_VECTOR_SYSCALL;
    user_segments(frame);
}

void KiInitializeUserContext(PCONTEXT context, ULONG64 pc, ULONG64 sp, ULONG64 arg0, ULONG64 arg1, ULONG64 teb)
{
    memset(context, 0, sizeof(*context));
    context->ContextFlags = CONTEXT_FULL;
    context->Rip = pc;
    context->Rsp = sp - 8;
    context->Rcx = arg0;
    context->Rdx = arg1;
    context->EFlags = EFLAGS_IF | 0x2;
    context->MxCsr = MXCSR_DEFAULT;
    context->FltSave.MxCsr = MXCSR_DEFAULT;
    context->FltSave.ControlWord = 0x27F;
    context->SegCs = KGDT64_R3_CODE | RPL_USER;
    context->SegSs = context->SegDs = context->SegEs = context->SegGs = KGDT64_R3_DATA | RPL_USER;
    context->SegFs = KGDT64_R3_CMTEB | RPL_USER;
}

void KiTrapFrameToContext(const KTRAP_FRAME *frame, CONTEXT *ctx, ULONG flags)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->ContextFlags = flags;
    ctx->Rax = frame->Rax;
    ctx->Rcx = frame->Rcx;
    ctx->Rdx = frame->Rdx;
    ctx->Rbx = frame->Rbx;
    ctx->Rsp = frame->Rsp;
    ctx->Rbp = frame->Rbp;
    ctx->Rsi = frame->Rsi;
    ctx->Rdi = frame->Rdi;
    ctx->R8 = frame->R8;
    ctx->R9 = frame->R9;
    ctx->R10 = frame->R10;
    ctx->R11 = frame->R11;
    ctx->R12 = frame->R12;
    ctx->R13 = frame->R13;
    ctx->R14 = frame->R14;
    ctx->R15 = frame->R15;
    ctx->Rip = frame->Rip;
    ctx->EFlags = (ULONG)frame->Rflags;
    ctx->SegCs = (USHORT)frame->Cs;
    ctx->SegSs = (USHORT)frame->Ss;
    ctx->SegDs = ctx->SegEs = ctx->SegGs = KGDT64_R3_DATA | RPL_USER;
    ctx->SegFs = KGDT64_R3_CMTEB | RPL_USER;
    ctx->MxCsr = frame->MxCsr;
    ctx->FltSave.MxCsr = frame->MxCsr;
    ctx->FltSave.MxCsr_Mask = 0xFFFF;
    ctx->FltSave.ControlWord = 0x27F;
    if (frame->Flags & KTRAP_FLAG_FP_SAVED)
        memcpy(ctx->FltSave.XmmRegisters, frame->Xmm, sizeof(frame->Xmm));
}

/* copies the parts of a context the flags name into another. */
void KiMergeContext(CONTEXT *to, const CONTEXT *from, ULONG flags)
{
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        to->Rip = from->Rip;
        to->Rsp = from->Rsp;
        to->EFlags = from->EFlags;
        to->SegCs = from->SegCs;
        to->SegSs = from->SegSs;
    }
    if ((flags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        to->Rax = from->Rax;
        to->Rcx = from->Rcx;
        to->Rdx = from->Rdx;
        to->Rbx = from->Rbx;
        to->Rbp = from->Rbp;
        to->Rsi = from->Rsi;
        to->Rdi = from->Rdi;
        to->R8 = from->R8;
        to->R9 = from->R9;
        to->R10 = from->R10;
        to->R11 = from->R11;
        to->R12 = from->R12;
        to->R13 = from->R13;
        to->R14 = from->R14;
        to->R15 = from->R15;
    }
    if ((flags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        to->SegDs = from->SegDs;
        to->SegEs = from->SegEs;
        to->SegFs = from->SegFs;
        to->SegGs = from->SegGs;
    }
    if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
        to->MxCsr = from->MxCsr;
        to->FltSave = from->FltSave;
    }
    if ((flags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS) {
        to->Dr0 = from->Dr0;
        to->Dr1 = from->Dr1;
        to->Dr2 = from->Dr2;
        to->Dr3 = from->Dr3;
        to->Dr6 = from->Dr6;
        to->Dr7 = from->Dr7;
    }
    to->ContextFlags = flags;
}

void KiContextToTrapFrame(const CONTEXT *ctx, PKTRAP_FRAME frame, ULONG flags, KPROCESSOR_MODE mode)
{
    if ((flags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        frame->Rax = ctx->Rax;
        frame->Rcx = ctx->Rcx;
        frame->Rdx = ctx->Rdx;
        frame->Rbx = ctx->Rbx;
        frame->Rbp = ctx->Rbp;
        frame->Rsi = ctx->Rsi;
        frame->Rdi = ctx->Rdi;
        frame->R8 = ctx->R8;
        frame->R9 = ctx->R9;
        frame->R10 = ctx->R10;
        frame->R11 = ctx->R11;
        frame->R12 = ctx->R12;
        frame->R13 = ctx->R13;
        frame->R14 = ctx->R14;
        frame->R15 = ctx->R15;
    }
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        frame->Rip = ctx->Rip;
        frame->Rsp = ctx->Rsp;
        if (mode == UserMode) {
            /* user mode may change only the arithmetic and trace flags, and stays in user mode, 64 or 32-bit. */
            frame->Rflags = (ctx->EFlags & EFLAGS_USER_MASK) | EFLAGS_IF | 0x2;
            user_segments(frame);
            if (ctx->SegCs == (KGDT64_R3_CMCODE | RPL_USER))
                frame->Cs = KGDT64_R3_CMCODE | RPL_USER;
        } else {
            frame->Rflags = ctx->EFlags;
            frame->Cs = ctx->SegCs;
            frame->Ss = ctx->SegSs;
        }
    }
    if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
        memcpy(frame->Xmm, ctx->FltSave.XmmRegisters, sizeof(frame->Xmm));
        frame->MxCsr = ctx->MxCsr & 0xFFFF;
        frame->Flags |= KTRAP_FLAG_FP_SAVED;
    }
}

/*
 * like on windows, the user apc dispatcher finds the interrupted CONTEXT at its
 * sp, the routine and arguments in the home slots, then a machine frame for unwinding.
 */
BOOLEAN KiSetupUserApc(PKTRAP_FRAME frame, PVOID dispatcher, PKNORMAL_ROUTINE routine, PVOID context, PVOID arg1,
                       PVOID arg2)
{
    CONTEXT ctx;
    KiTrapFrameToContext(frame, &ctx, CONTEXT_FULL);
    ctx.P1Home = (ULONG64)context;
    ctx.P2Home = (ULONG64)arg1;
    ctx.P3Home = (ULONG64)arg2;
    ctx.P4Home = (ULONG64)routine;
    ULONG64 machine = ((user_stack(frame) - 0x80) & ~15ull) - 0x30;
    ULONG64 sp = machine - sizeof(CONTEXT);
    ULONG64 mframe[5] = {frame->Rip, frame->Cs, frame->Rflags, frame->Rsp, frame->Ss};
    if (!NT_SUCCESS(KiCopyToUser((PVOID)machine, mframe, sizeof(mframe))) ||
        !NT_SUCCESS(KiCopyToUser((PVOID)sp, &ctx, sizeof(ctx))))
        return FALSE;
    frame->Rsp = sp;
    frame->Rip = (ULONG64)dispatcher;
    user_segments(frame);
    /* like KiInitializeUserApc, the apc dispatcher is reached through the instrumentation callback. */
    KiCurrentThread()->InstrumentReturn = TRUE;
    return TRUE;
}

/*
 * windows' layout for KiUserExceptionDispatcher: at its sp the CONTEXT and its CONTEXT_EX, the EXCEPTION_RECORD at
 * 0x4F0, then at 0x590 a machine frame with the faulting rip and rsp, as its unwind codes describe. it takes nothing
 * in registers.
 */
BOOLEAN KiSetupUserException(PKTRAP_FRAME frame, PVOID dispatcher, PEXCEPTION_RECORD record)
{
    CONTEXT ctx;
    KiTrapFrameToContext(frame, &ctx, CONTEXT_FULL);
    PKTHREAD thread = KiCurrentThread();
    if ((thread->UserDr7 & 0xFF) || record->ExceptionCode == (NTSTATUS)0x80000004L) {
        ctx.ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        KiGetThreadDebug(thread, &ctx);
    }
    ULONG64 machine = ((user_stack(frame) - 0x80) & ~15ull) - 0x30;
    ULONG64 ctx_addr = machine - 0x590;
    ULONG64 rec = ctx_addr + 0x4F0;
    MIME_STATIC_ASSERT(sizeof(EXCEPTION_RECORD) <= 0xA0 && sizeof(CONTEXT) == 0x4D0, "dispatcher layout");
    /* CONTEXT_EX: the whole and the legacy part start at the context, there is no extended state. */
    LONG context_ex[6] = {-(LONG)sizeof(CONTEXT), (LONG)sizeof(CONTEXT) + 0x18, -(LONG)sizeof(CONTEXT),
                          (LONG)sizeof(CONTEXT), 0x18, 0};
    ULONG64 mframe[5] = {frame->Rip, frame->Cs, frame->Rflags, frame->Rsp, frame->Ss};
    if (!NT_SUCCESS(KiCopyToUser((PVOID)machine, mframe, sizeof(mframe))) ||
        !NT_SUCCESS(KiCopyToUser((PVOID)rec, record, sizeof(*record))) ||
        !NT_SUCCESS(KiCopyToUser((PVOID)(ctx_addr + sizeof(CONTEXT)), context_ex, sizeof(context_ex))) ||
        !NT_SUCCESS(KiCopyToUser((PVOID)ctx_addr, &ctx, sizeof(ctx))))
        return FALSE;
    frame->Rsp = ctx_addr;
    /* the dispatcher runs without the trap flag, the context keeps it. */
    frame->Rflags &= ~0x100ull;
    frame->Rip = (ULONG64)dispatcher;
    KiCurrentThread()->InstrumentReturn = TRUE;
    user_segments(frame);
    return TRUE;
}

/*
 * the layout of windows' KiUserCallbackDispatcher: from its sp, the home slots, the api index and the arguments with
 * their length, then a machine frame with the rip and rsp of the system call, which its unwind codes describe. the
 * registers carry the arguments too, for xta64's way in.
 */
BOOLEAN KiSetupUserCallback(PKTRAP_FRAME frame, const KTRAP_FRAME *trap, PVOID dispatcher, ULONG api,
                            const void *input, ULONG input_length)
{
    ULONG64 args = (trap->Rsp - 0x80 - input_length) & ~15ull;
    if (input_length && !NT_SUCCESS(KiCopyToUser((PVOID)args, input, input_length)))
        return FALSE;
    ULONG64 machine = args - 0x30;
    ULONG64 sp = machine - 0x30;
    ULONG64 mframe[5] = {trap->Rip, trap->Cs, trap->Rflags, trap->Rsp, trap->Ss};
    ULONG64 home[6] = {0, 0, 0, 0, args, (ULONG64)input_length | (ULONG64)api << 32};
    if (!NT_SUCCESS(KiCopyToUser((PVOID)machine, mframe, sizeof(mframe))) ||
        !NT_SUCCESS(KiCopyToUser((PVOID)sp, home, sizeof(home))))
        return FALSE;
    memset(frame, 0, sizeof(*frame));
    frame->Rip = (ULONG64)dispatcher;
    frame->Rsp = sp;
    frame->Rcx = api;
    frame->Rdx = args;
    frame->R8 = input_length;
    frame->Rflags = EFLAGS_IF | 0x2;
    frame->MxCsr = trap->MxCsr;
    frame->Vector = KTRAP_VECTOR_SYSCALL;
    user_segments(frame);
    return TRUE;
}

void KiDumpTrapFrame(const char *what, const KTRAP_FRAME *frame)
{
    KiLogPrintf("%s: rip %p rsp %p cr2 %p vector %llx error %llx rflags %llx cs %llx", what, (PVOID)frame->Rip,
                (PVOID)frame->Rsp, (PVOID)frame->Cr2, frame->Vector, frame->ErrorCode, frame->Rflags, frame->Cs);
    KiLogPrintf("  rax %016llx rbx %016llx rcx %016llx rdx %016llx", frame->Rax, frame->Rbx, frame->Rcx, frame->Rdx);
    KiLogPrintf("  rsi %016llx rdi %016llx rbp %016llx r8  %016llx", frame->Rsi, frame->Rdi, frame->Rbp, frame->R8);
    KiLogPrintf("  r9  %016llx r10 %016llx r11 %016llx r12 %016llx", frame->R9, frame->R10, frame->R11, frame->R12);
    KiLogPrintf("  r13 %016llx r14 %016llx r15 %016llx", frame->R13, frame->R14, frame->R15);
    /* a call through a bad pointer left its return address at the stack top. */
    ULONG64 sp = frame->Rsp;
    if (sp && !(sp & 7) && MmIsAddressValid((PVOID)sp) && MmIsAddressValid((PVOID)(sp + 24))) {
        ULONG64 *top = (ULONG64 *)sp;
        KiLogPrintf("  stack %016llx %016llx %016llx %016llx", top[0], top[1], top[2], top[3]);
    }
    /* the frame pointer chain, when the code keeps one. */
    ULONG64 fp = frame->Rbp;
    for (int depth = 0; depth < 16 && fp && (fp & 7) == 0; depth++) {
        if (!MmIsAddressValid((PVOID)fp) || !MmIsAddressValid((PVOID)(fp + 8)))
            break;
        ULONG64 *rec = (ULONG64 *)fp;
        KiLogPrintf("  frame %d: %p", depth, (PVOID)rec[1]);
        fp = rec[0];
    }
}
