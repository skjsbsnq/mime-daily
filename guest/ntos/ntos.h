/* mime kernel internal interface. */
#ifndef MIME_NTOS_H
#define MIME_NTOS_H

#define MIME_KERNEL 1
#include <mime/abi.h>
#include <mime/ddk.h>
#include <mime/ntapi.h>
#include <mime/mitigation.h>

#include "../rtl/rtl.h"

#define KI_TAG(a, b, c, d) ((ULONG)(a) | (ULONG)(b) << 8 | (ULONG)(c) << 16 | (ULONG)(d) << 24)

#ifdef __x86_64__
#include "arch/x64/arch.h"
#else
#include "arch/arm64/arch.h"
#endif

[[gnu::returns_twice]] int KiSetJump(KJUMP_BUFFER *buffer);
DECLSPEC_NORETURN void KiLongJump(KJUMP_BUFFER *buffer, int value);
void KiThreadStartup(void);
DECLSPEC_NORETURN void KiEnterUserMode(PKTRAP_FRAME frame);
NTSTATUS KiCallUserMode(ULONG64 *callback_sp_slot, PKTRAP_FRAME frame);
DECLSPEC_NORETURN void KiCallbackReturnInternal(ULONG64 callback_sp, NTSTATUS status);
ULONG64 KiCallService(PVOID routine, ULONG64 *args, ULONG stack_args);

/* ------------------------------------------------------------------ hal */

extern MimeBootInfo *HalBootInfo;
extern MimeSharedPage *HalSharedPage;

ULONG64 HalHypercall(ULONG64 nr, ULONG64 a1, ULONG64 a2, ULONG64 a3, ULONG64 a4, ULONG64 a5, ULONG64 a6,
                     PULONG64 value);
/*
 * for host calls that can take milliseconds, like a file flush: the kernel lock is released meanwhile.
 * the caller holds no spin lock, is below DISPATCH_LEVEL and relies on nothing only the kernel lock guards.
 */
ULONG64 HalHypercallUnlocked(ULONG64 nr, ULONG64 a1, ULONG64 a2, ULONG64 a3, ULONG64 a4, ULONG64 a5, ULONG64 a6,
                             PULONG64 value);
/* kernel memory to kernel memory, without the kernel lock when the caller holds it. */
void KiCopyUnlocked(void *to, const void *from, SIZE_T length);
void KiZeroUnlocked(void *to, SIZE_T length);
void HalInitialize(MimeBootInfo *boot);
void HalLog(const char *text, SIZE_T length);
DECLSPEC_NORETURN void HalPanic(const char *text);
ULONG64 HalPhysicalOf(const void *va);
/* the emulated microsoft hypervisor of arm64, by SMCCC function and hypercall input value. */
ULONG64 HalHyperVCall(ULONG64 input, ULONG64 in, ULONG64 out);
void *HalPhysmap(ULONG64 pa);
ULONG64 HalReadCounter(void);
void HalArmTimer(ULONG64 deadline_counter);
/* the system files mapped by the host, see MimeRomHeader. paths are relative to C:. */
const MimeRomEntry *HalRomFind(PCWSTR path, ULONG chars);
const MimeRomEntry *HalRomEntry(ULONG index); /* NULL past the last entry. */
ULONG64 HalRomFiletime(void);                 /* the time of every rom file. */
ULONG64 HalRomPhysical(const MimeRomEntry *entry);
BOOLEAN HalIsRomPhysical(ULONG64 pa);
ULONG HalAcknowledgeInterrupt(void); /* the interrupt id, 1020 or above when none is pending. */
void HalEndOfInterrupt(ULONG intid);
void HalInitializeArch(void);
void HalInitializeProcessor(void);
void HalSendIpi(ULONG processor);
void HalSendIpiMask(ULONG64 mask);
ULONG NTAPI HalGetBusDataByOffset(ULONG type, ULONG bus, ULONG slot, PVOID buffer, ULONG offset, ULONG length);
ULONG NTAPI HalGetBusData(ULONG type, ULONG bus, ULONG slot, PVOID buffer, ULONG length);
ULONG NTAPI HalSetBusDataByOffset(ULONG type, ULONG bus, ULONG slot, PVOID buffer, ULONG offset, ULONG length);
ULONG NTAPI HalSetBusData(ULONG type, ULONG bus, ULONG slot, PVOID buffer, ULONG length);
#ifdef __x86_64__
void HalSendFlushIpi(ULONG64 mask);
#endif
void HalDisarmTimer(void);
ULONG64 HalCounterToHns(ULONG64 counter_delta);
ULONG64 HalHnsToCounter(ULONG64 hns);

void KiLogPrintf(const char *fmt, ...);
void KiBootStamp(const char *what);
void KiTimelineFault(ULONG64 started, ULONG kind, ULONG address_page);
void KiTraceUserStack(ULONG64 pc, ULONG64 sp);
void KiTraceUserFrames(PKTRAP_FRAME frame);
BOOLEAN KiDescribeUserAddress(ULONG_PTR va, char *out, ULONG size);
void KiFormatUserStack(PEPROCESS process, ULONG64 sp, char *out, ULONG size);
#define KdPrint(args) KiLogPrintf args
#define MIME_TRACE(...) KiLogPrintf(__VA_ARGS__)

#define ASSERT(e)                                                                                                 \
    do {                                                                                                          \
        if (!(e))                                                                                                 \
            KiAssertFailed(#e, __FILE__, __LINE__);                                                               \
    } while (0)
DECLSPEC_NORETURN void KiAssertFailed(const char *expr, const char *file, int line);

/* ------------------------------------------------------------------ ke */

typedef enum _KTHREAD_STATE {
    Initialized,
    Ready,
    Running,
    Standby,
    Terminated,
    Waiting,
    Transition,
    DeferredReady,
} KTHREAD_STATE;

typedef struct _KWAIT_BLOCK {
    LIST_ENTRY WaitListEntry;
    struct _KTHREAD *Thread;
    PVOID Object;
    struct _KWAIT_BLOCK *NextWaitBlock;
    USHORT WaitKey;
    UCHAR WaitType;
    UCHAR BlockState;
    ULONG Pad;
} KWAIT_BLOCK, *PKWAIT_BLOCK;

#define THREAD_WAIT_OBJECTS 3
#define MAXIMUM_WAIT_OBJECTS 64
#define TIMER_WAIT_BLOCK 3
#define LOW_PRIORITY 0
#define LOW_REALTIME_PRIORITY 16
#define HIGH_PRIORITY 31
#define MAXIMUM_PRIORITY 32

typedef struct _KTHREAD {
    DISPATCHER_HEADER Header;
    ULONG64 KernelSp;
    PVOID InitialStack;
    PVOID StackLimit;
    PVOID StackAllocation;
    SIZE_T StackAllocationSize;
    PKTRAP_FRAME TrapFrame;
    struct _KPROCESS *Process;
    struct _KPROCESS *ApcStateProcess; /* the attached process, or Process. */
    PTEB Teb;
    PVOID Teb32; /* the 32-bit teb of a wow64 thread, its fs base. */
    LIST_ENTRY ThreadListEntry;
    LIST_ENTRY ReadyListEntry;
    volatile UCHAR State;
    KPROCESSOR_MODE PreviousMode;
    KPROCESSOR_MODE WaitMode;
    BOOLEAN Alertable;
    BOOLEAN Alerted[2];
    volatile BOOLEAN UserApcPending;
    volatile BOOLEAN Terminating;
    SCHAR Priority;
    SCHAR BasePriority;
    SCHAR Saturation;      /* sign of a base priority set as a limit: -1 idle, 1 time critical. */
    BOOLEAN DisableBoost;  /* recorded, nothing boosts. */
    UCHAR IdealProcessor;  /* recorded, nothing honours it. */
    BOOLEAN KernelLocked;  /* x64: switched away from with the kernel lock held, and goes on with it, see KiSwapThread. */
    ULONG64 Affinity;      /* the processors it may run on. */
    UCHAR WaitReason;
    BOOLEAN WaitIrqlRaised;
    UCHAR Processor; /* the processor it runs or last ran on. */
    BOOLEAN IdleThread;
    LONG Quantum;
    LONG_PTR WaitStatus;
    PKWAIT_BLOCK WaitBlockList;
    KWAIT_BLOCK WaitBlock[THREAD_WAIT_OBJECTS + 1];
    KTIMER Timer;
    LIST_ENTRY MutantListHead;
    LIST_ENTRY ApcListHead[2]; /* kernel, user. */
    volatile BOOLEAN KernelApcPending;
    SHORT KernelApcDisable;
    SHORT SpecialApcDisable;
    ULONG64 CallbackSp;
    ULONG CallbackDepth;
    ULONG CallbackResultLength;
    PVOID CallbackResult;
    PVOID Win32Thread;
    KJUMP_BUFFER *FaultRecovery;
    NTSTATUS FaultStatus; /* the status of an unresolved fault that is not an access violation, see KiApplyFaultStatus. */
    ULONG64 ContextSwitches;
    ULONG WaitTime; /* low shared tick count at the start of the wait */
    USHORT SystemCallNumber;
    ULONG_PTR FirstArgument;
    ULONG64 BlockedTicks; /* counter ticks spent switched out, to tell a service's work from its waiting. */
    ULONG LockReason;     /* x64: what the thread held the kernel lock for when it was switched away from. */
    ULONG FastReason;     /* x64: the service that came without the kernel lock, for when it takes it to end. */
    BOOLEAN ForeignKept;  /* x64: a foreign driver's code without the lock left it held at dispatch level. */
    BOOLEAN ForeignUnlocked; /* x64: a foreign driver's system thread, whose code runs without the lock. */
    UCHAR ForeignCount;      /* x64: its frames that hold the lock for it, the first eight in ForeignFrames. */
    ULONG_PTR ForeignFrames[8];
    ULONG64 KernelTime;
    ULONG64 UserTime;
    ULONG SuspendCount;
    BOOLEAN SuspendApcActive;
    BOOLEAN Suspended;
    PVOID UserSuspendGate;
    /* another thread set the context while this one was in a system call, see KiSystemService. */
    BOOLEAN ContextSetInService;
    /* the next return to user mode goes through the process's instrumentation callback, see KiExitToUserMode. */
    BOOLEAN InstrumentReturn;
    /* x64: in a system service that came without the kernel lock, see KiFastSystemService. */
    BOOLEAN FastService;
    KEVENT SuspendEvent;
    KSEMAPHORE SuspendSemaphore;
    KAPC SuspendApc;
    KEVENT AlertByIdEvent; /* NtAlertThreadByThreadId, sticky until the next NtWaitForAlertByThreadId. */
    PVOID XSaveArea; /* x64: the extended state saved when switched out, NULL for system threads. */
    /* x64: the hardware breakpoints a context set, loaded while the thread runs, see KiSetThreadDebug. */
    ULONG64 UserDr[4];
    ULONG64 UserDr6, UserDr7;
    /* which process the apc state belongs to; a normal kernel apc runs with this cleared. */
    CCHAR ApcStateIndex;
    BOOLEAN KernelApcInProgress;
} KTHREAD;

MIME_STATIC_ASSERT(sizeof(KTHREAD) == 928, "kthread size");
MIME_STATIC_ASSERT(offsetof(KTHREAD, Teb) == 88, "kthread teb");
MIME_STATIC_ASSERT(offsetof(KTHREAD, Teb32) == 96, "kthread teb32");
MIME_STATIC_ASSERT(offsetof(KTHREAD, ForeignKept) == 584, "kthread foreign kept");
MIME_STATIC_ASSERT(offsetof(KTHREAD, XSaveArea) == 864, "kthread xsave area");
MIME_STATIC_ASSERT(offsetof(KTHREAD, KernelApcInProgress) == 921, "kthread apc progress");

typedef struct _KPROCESS {
    DISPATCHER_HEADER Header;
    ULONG64 DirectoryTableBase; /* the root table's physical address, with the asid in bits 63:48 on arm64. */
    ULONG64 *PageDirectory; /* physmap address of the root table. */
    USHORT Asid;
    SCHAR BasePriority;
    UCHAR Pad;
    ULONG64 Affinity;
    LIST_ENTRY ThreadListHead;
    volatile LONG ActiveThreads;
} KPROCESS;

#define MAXIMUM_PROCESSORS 64

/* an idle processor runs a thread or leaves, spins on its flags, or is halted. */
#define KI_IDLE_RUNNING 0
#define KI_IDLE_POLLING 1
#define KI_IDLE_HALTED 2

/* the kinds of service KiFastSystemService does without the kernel lock. */
#define KI_FAST_SERVICE_KINDS 13

typedef struct _KPRCB {
    ULONG Number;
    ULONG Pad;
    struct _KTHREAD *CurrentThread;
    struct _KTHREAD *NextThread;
    struct _KTHREAD *IdleThread;
    ULONG64 TickTime; /* interrupt time of the last clock tick charged on this processor. */
    volatile BOOLEAN DispatchPending;
    volatile BOOLEAN DpcPending;
    volatile UCHAR IdleState; /* KI_IDLE_*: whether an idle processor looks for work itself or must be interrupted. */
    BOOLEAN InDpc;
    BOOLEAN IdleWaiting; /* x64: inside KiIdleWait, where an interrupt leaves dpcs and the switch to the idle loop. */
    SINGLE_LIST_ENTRY DpcHead;
    PSINGLE_LIST_ENTRY *DpcTail;
    ULONG64 InterruptCount;
    ULONG64 ContextSwitches;
    ULONG64 DpcCount;
    ULONG64 IdleTicks;
    ULONG64 KernelTime, UserTime; /* charged with the threads' at each clock tick, in 100ns. */
    ULONG64 InterruptTime, DpcTime; /* time in interrupt handlers and dpcs, part of KernelTime. */
    ULONG64 IpiSent, IpiReceived;
    ULONG64 PendingSince; /* interrupt time an idle processor was asked to dispatch, 0 when not. */
    ULONG64 TimerArmed;   /* counter value the timer is set to, 0 when unset. on x64 it fires once. */
    ULONG64 DeferredIpis; /* processors to interrupt once this one lets go of the kernel lock, see KiSendIpi. */
    ULONG64 IdlePoll;     /* counter ticks an idle processor watches its flags before it halts, see KiIdleWait. */
    ULONG64 HaltedSince;  /* counter value at the start of the idle wait that halted, 0 once an interrupt ended it. */
    ULONG64 IdlePolls, IdleHalts; /* idle waits ended while watching, and by an interrupt after halting. */
    ULONG DispatcherDepth;        /* times this processor took the dispatcher lock and has not let go. */
    UCHAR UnlockWork;             /* KI_UNLOCK_*: exits to the host put off until the dispatcher lock is let go. */
    ULONG64 DispatcherTaken, DispatcherWaited, DispatcherWaitTicks;
    /*
     * services done without the kernel lock by kind, see KiFastSystemService, then those that took it to end, then
     * the ones win32k answered. last the interrupts taken in user mode without it, and those that took it to end.
     */
    ULONG64 FastServices[KI_FAST_SERVICE_KINDS], FastServicesLocked, FastWin32Services, FastInterrupts,
        FastInterruptsLocked;
    volatile ULONG ActiveAsid;   /* ASID currently loaded in CR3 on this processor (0 for system/idle). */
    volatile ULONG64 ActiveCr3;  /* physical CR3 currently loaded on this processor. */
    volatile ULONG64 EvictCr3;   /* non-zero physical CR3 an idle processor must switch off before it is freed. */
} KPRCB, *PKPRCB;

MIME_STATIC_ASSERT(sizeof(KPRCB) == 392, "kprcb size");
MIME_STATIC_ASSERT(offsetof(KPRCB, Number) == 0, "kprcb number");
MIME_STATIC_ASSERT(offsetof(KPRCB, CurrentThread) == 8, "kprcb thread");
MIME_STATIC_ASSERT(offsetof(KPRCB, DeferredIpis) == 160, "kprcb deferred ipis");
MIME_STATIC_ASSERT(offsetof(KPRCB, DispatcherDepth) == 200, "kprcb dispatcher depth");
MIME_STATIC_ASSERT(offsetof(KPRCB, ActiveAsid) == 368, "kprcb active asid");
MIME_STATIC_ASSERT(offsetof(KPRCB, ActiveCr3) == 376, "kprcb active cr3");
MIME_STATIC_ASSERT(offsetof(KPRCB, EvictCr3) == 384, "kprcb evict cr3");

#define KI_UNLOCK_TIMER 1 /* the timer is to be set to TimerArmed. */
#define KI_UNLOCK_IPI 2   /* DeferredIpis are to be sent, when the kernel lock is not held too. */

#ifdef __x86_64__
/* descriptor tables and the system call stack switch first, then the kernel's fields. */
typedef struct _KPCR {
    ULONG64 *GdtBase;
    PUCHAR TssBase;
    ULONG64 UserRsp; /* scratch for the system call entry. */
    struct _KPCR *Self;
    PKPRCB CurrentPrcb;
    ULONG64 KernelRsp; /* top of the trap frame of the thread in user mode. */
    PVOID IdtBase;
    ULONG64 Pad0[3];
    volatile KIRQL Irql;
    volatile UCHAR UserMode; /* set while the processor runs user mode, see entry.S. */
    volatile UCHAR IdleSleeping; /* in the idle wait without the kernel lock, see KiIdleWait. */
    volatile UCHAR FlushPending; /* KPCR_FLUSH_* the processor owes before using translations again. */
    ULONG ApicId;
    ULONG64 SavedInterruptState; /* interrupt flag before irql rose above DISPATCH_LEVEL. */
    ULONG64 Gdt[12];
    UCHAR Tss[0x68];
    UCHAR Pad1[0x180 - 0x60 - 12 * 8 - 0x68];
    KPRCB Prcb;
} KPCR, *PKPCR;
MIME_STATIC_ASSERT(offsetof(KPCR, Self) == KPCR_SELF, "pcr self");
MIME_STATIC_ASSERT(offsetof(KPCR, KernelRsp) == KPCR_KERNEL_RSP, "pcr kernel rsp");
MIME_STATIC_ASSERT(offsetof(KPCR, Irql) == KPCR_IRQL, "pcr irql");
MIME_STATIC_ASSERT(offsetof(KPCR, FlushPending) == KPCR_FLUSH_PENDING, "pcr flush");
MIME_STATIC_ASSERT(offsetof(KPCR, FlushPending) == 0x53, "pcr flush pending layout");
MIME_STATIC_ASSERT(offsetof(KPCR, ApicId) == 0x54, "pcr apic id layout");
MIME_STATIC_ASSERT(offsetof(KPCR, Prcb) == KPCR_PRCB, "pcr prcb");
MIME_STATIC_ASSERT(sizeof(KPCR) == 776, "kpcr x64 size");
MIME_STATIC_ASSERT(offsetof(KPCR, Prcb.CurrentThread) == KPCR_CURRENT_THREAD, "pcr thread");
#else
typedef struct _KPCR {
    struct _KPCR *Self;
    PKPRCB CurrentPrcb;
    volatile KIRQL Irql;
    volatile UCHAR UserMode; /* set while the processor runs user mode, see vectors.S. */
    UCHAR Pad[6];
    ULONG64 SavedInterruptState; /* interrupt mask before irql rose above DISPATCH_LEVEL. */
    volatile UCHAR *Redistributor;
    KPRCB Prcb;
} KPCR, *PKPCR;
#endif

#ifndef __x86_64__
/* with interrupts off, so the thread cannot move between finding its processor and reading the level. */
FORCEINLINE UCHAR KiCurrentIrql(void)
{
    ULONG64 state = KiDisableInterrupts();
    UCHAR irql = KeGetPcr()->Irql;
    KiRestoreInterrupts(state);
    return irql;
}
#endif

MIME_STATIC_ASSERT(offsetof(KPCR, Prcb.Number) == KPCR_NUMBER, "pcr number");
MIME_STATIC_ASSERT(offsetof(KPCR, Prcb.DeferredIpis) == KPCR_DEFERRED_IPIS, "pcr deferred ipis");
MIME_STATIC_ASSERT(offsetof(KPCR, UserMode) == KPCR_USER_MODE, "pcr user mode");
#ifndef __x86_64__
MIME_STATIC_ASSERT(sizeof(KPCR) == 432, "kpcr arm64 size");
MIME_STATIC_ASSERT(offsetof(KPCR, UserMode) == 17, "kpcr arm64 user mode layout");
MIME_STATIC_ASSERT(offsetof(KPCR, Prcb) == 40, "kpcr arm64 prcb layout");
#endif

extern KPCR KiBootPcr;
extern PKPRCB KiProcessorBlock[MAXIMUM_PROCESSORS];
extern ULONG KeNumberProcessors;

/* ready threads are shared by all processors, under the dispatcher lock. */
extern LIST_ENTRY KiReadyListHead[MAXIMUM_PRIORITY];
extern ULONG KiReadySummary;

FORCEINLINE PKPRCB KeGetCurrentPrcb(void)
{
    return KeGetPcr()->CurrentPrcb;
}

/*
 * one gs relative load on x64: reading the processor block first and its thread after could give another processor's
 * thread to code that was moved in between.
 */
FORCEINLINE PKTHREAD KiCurrentThread(void)
{
#ifdef __x86_64__
    PKTHREAD thread;
    __asm__ volatile("movq %%gs:%c1, %0" : "=r"(thread) : "i"(KPCR_CURRENT_THREAD));
    return thread;
#else
    ULONG64 state = KiDisableInterrupts();
    PKTHREAD thread = KeGetPcr()->CurrentPrcb->CurrentThread;
    KiRestoreInterrupts(state);
    return thread;
#endif
}

/*
 * the kernel lock: held whenever a processor runs mime's kernel code with interrupts enabled, the code of a
 * foreign driver's system thread aside on x64, see arch/x64/foreign.c. entering the
 * kernel from user mode takes it and returning releases it, see vectors.S, and the idle loop drops it
 * only around wfi. user mode runs on every processor at once, while kernel code keeps uniprocessor
 * rules: masking interrupts excludes every other kernel path.
 *
 * x64 has the dispatcher lock for the scheduler, and there an idle processor has no kernel lock at all:
 * see idle_loop and KiSwapThread. the one place it opens interrupts without it is KiIdleWait.
 */
/* the lock word first, then the KI_LOCK_* words: owner, sleepers in the host, holder, time taken, ticks held. */
extern volatile ULONG KiKernelLock[32];
extern ULONG64 KiLongHoldTicks;
extern UCHAR KiProfileStats, KiProfileTiming;
void KiNoteLongHold(ULONG64 held);
extern ULONG64 HalHypercallCalls[64], HalHypercallTicks[64], HalHypercallLongest[64], HalHypercallLockedTicks[64];
#define KI_ASSERT_KERNEL_LOCK()                                                                                   \
    do {                                                                                                          \
        if (KiKernelLock[KI_LOCK_OWNER] != KeGetCurrentPrcb()->Number)                                            \
            KeBugCheckEx(0xDEAD10C, KiKernelLock[KI_LOCK_OWNER], KeGetCurrentPrcb()->Number, __LINE__, 0);        \
    } while (0)
extern ULONG64 KiKernelLockPhys;
extern ULONG64 KiLockStats[MAXIMUM_PROCESSORS][8];
void KiNoteLockWait(ULONG reason);
void KiAcquireKernelLock(void);
void KiReleaseKernelLock(void);

/* arch/x64/foreign.c: the drivers mime did not build. a lock held for their calls is named by this reason. */
#define KI_LOCK_REASON_FOREIGN (0x2001 + 0xF1)
extern BOOLEAN KiForeignDirect, KiForeignUnlock;
BOOLEAN KiFaultStackBounds(ULONG_PTR address, ULONG_PTR *top);
void KiForeignRun(PKSTART_ROUTINE routine, PVOID context);
BOOLEAN KiIsForeignCaller(ULONG_PTR return_address);
void KiForeignTrapTaken(PKTRAP_FRAME frame);
void KiForeignRestore(PCONTEXT context);
typedef struct _KI_FOREIGN_IMAGE {
    struct _KI_FOREIGN_IMAGE *Next;
    ULONG_PTR Base;
    SIZE_T Size;
} KI_FOREIGN_IMAGE;
void KiNoteForeignImage(KI_FOREIGN_IMAGE *image, PVOID base, SIZE_T size);
void KiForgetForeignImage(KI_FOREIGN_IMAGE *image);
void KiInitializeForeignImports(PVOID (*resolve)(const char *name));
BOOLEAN KiIsForeignCode(ULONG_PTR pc);
PVOID KiForeignImport(PVOID target, const char *name);
void KiObserveKernelInterrupt(PKTRAP_FRAME frame, KIRQL irql);
void KiDumpForeignStats(void);

/*
 * a real lock, held with interrupts off for a few instructions and never across a wait: what the services that run
 * without the kernel lock share with the rest of the kernel is changed under one.
 */
FORCEINLINE ULONG64 KiAcquireRawLock(volatile LONG *lock)
{
    ULONG64 state = KiDisableInterrupts();
    while (__atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(lock, __ATOMIC_RELAXED))
            KiPause();
    return state;
}

FORCEINLINE void KiReleaseRawLock(volatile LONG *lock, ULONG64 state)
{
    __atomic_store_n(lock, 0, __ATOMIC_RELEASE);
    KiRestoreInterrupts(state);
}

#ifdef __x86_64__
/*
 * the dispatcher lock guards what the scheduler works on: thread states, ready queues, wait lists and timers.
 * it is a spin lock taken with interrupts off, which the processor that holds it may take again. it stays held
 * across a thread switch, and the thread switched to lets go of it. it is taken after the kernel lock, never
 * before. the exits to the host its holder would make, to set the timer or to interrupt a processor, wait
 * until it is let go.
 */
extern volatile ULONG KiDispatcherLock;
void KiDispatcherLockContended(void);
void KiDispatcherUnlockWork(PKPRCB prcb);
void KiDispatcherLockMissing(const char *what, PVOID caller);
void KiSettleTlbFlush(void);

FORCEINLINE ULONG64 KiAcquireDispatcherLock(void)
{
    ULONG64 state = KiDisableInterrupts();
    PKPCR pcr = KeGetPcr();
    if (pcr->Prcb.DispatcherDepth++ == 0) {
        if (__atomic_exchange_n(&KiDispatcherLock, 1, __ATOMIC_ACQUIRE))
            KiDispatcherLockContended();
        pcr->Prcb.DispatcherTaken++;
        /* what the lock guards is read through translations another processor may have changed meanwhile. */
        if (pcr->FlushPending)
            KiSettleTlbFlush();
    }
    return state;
}

FORCEINLINE void KiReleaseDispatcherLock(ULONG64 state)
{
    PKPRCB prcb = KeGetCurrentPrcb();
    if (--prcb->DispatcherDepth == 0) {
        __atomic_store_n(&KiDispatcherLock, 0, __ATOMIC_RELEASE);
        if (prcb->UnlockWork)
            KiDispatcherUnlockWork(prcb);
    }
    KiRestoreInterrupts(state);
}

/* whether this processor holds the lock. asked with interrupts off, or the answer is another processor's. */
FORCEINLINE BOOLEAN KiDispatcherLockHeld(void)
{
    return KeGetCurrentPrcb()->DispatcherDepth != 0;
}

#define KI_ASSERT_DISPATCHER_LOCK(what)                                                                           \
    do {                                                                                                          \
        if (__builtin_expect(!KiDispatcherLockHeld(), 0))                                                         \
            KiDispatcherLockMissing(what, __builtin_return_address(0));                                           \
    } while (0)
#else
/* interrupts off under the kernel lock: nothing else runs kernel code meanwhile. */
FORCEINLINE ULONG64 KiAcquireDispatcherLock(void)
{
    return KiDisableInterrupts();
}

FORCEINLINE void KiReleaseDispatcherLock(ULONG64 state)
{
    KiRestoreInterrupts(state);
}

FORCEINLINE BOOLEAN KiDispatcherLockHeld(void)
{
    return FALSE;
}

#define KI_ASSERT_DISPATCHER_LOCK(what)                                                                           \
    do {                                                                                                          \
        if (__builtin_expect(KiInterruptsEnabled(), 0))                                                           \
            KiDispatcherLockMissing(what, __builtin_return_address(0));                                           \
    } while (0)
void KiDispatcherLockMissing(const char *what, PVOID caller);
#endif

/* MIME_KERNEL_ARGS options that turn the lock free paths off, to tell what a failure depends on. */
#define KI_OPT_NO_FAST_FAULT 0x1
#define KI_OPT_NO_SECTION_FAULT 0x2
#define KI_OPT_NO_IDLE_SPIN 0x4
#define KI_OPT_EAGER_TIMER 0x8
#define KI_OPT_NO_ATTR_CACHE 0x10
#define KI_OPT_PRECISE_TIMERS 0x20
#define KI_OPT_NO_FAST_SERVICE 0x40
extern ULONG KiOptions;
extern UCHAR KiNoLockFlush;

void KiInitializeKernel(MimeBootInfo *boot);
void KiInitializeProcessor(PKPCR pcr);
void KiStartProcessors(void);
void KiSecondaryStartup(void);
void KiRequestDispatch(ULONG processor);
/* interrupts a processor, once the kernel lock is let go when this one holds it: it would only wait for it. */
void KiSendIpi(ULONG processor);
void KiInitializeScheduler(void);
void KiInitializeThread(PKTHREAD thread, PKPROCESS process, PVOID stack_top, PVOID stack_limit,
                        PKSTART_ROUTINE routine, PVOID context);
void KiReadyThread(PKTHREAD thread);
ULONG64 KiAllProcessors(void);
ULONG64 KiProcessAffinity(PKPROCESS process);
void KiSetAffinityThread(PKTHREAD thread, ULONG64 mask);
void KiSetAffinityProcess(PKPROCESS process, ULONG64 mask);
LONG KiQueryBasePriorityThread(PKTHREAD thread);
void KiSetBasePriorityThread(PKTHREAD thread, LONG increment);
void KiSetPriorityThread(PKTHREAD thread, int priority);
void KiSetBasePriorityProcess(PKPROCESS process, int base);
void KiInsertReadyThread(PKTHREAD thread);
void KiInterruptThread(PKTHREAD thread);
void KiStartThread(PKTHREAD thread);
void KiSwapThread(void);
void KiDispatchPendingWork(void);
void KiDeliverDpcs(void);
void KiChargeServiceTime(PKPRCB prcb, ULONG64 start_counter, BOOLEAN dpc);
void KiCheckPreemption(void);
NTSTATUS KiWaitObjects(ULONG count, PVOID objects[], WAIT_TYPE type, KWAIT_REASON reason, KPROCESSOR_MODE mode,
                       BOOLEAN alertable, PLARGE_INTEGER timeout, PKWAIT_BLOCK blocks);
void KiSignalWaiters(PDISPATCHER_HEADER object, KPRIORITY increment);
void KiUnwaitThread(PKTHREAD thread, LONG_PTR status);
void KiLeaveKernelQueue(PETHREAD thread);
extern ULONG64 KiActiveCpuMask;
enum { KI_TIMER2_NOTIFICATION_OBJECT = 24, KI_TIMER2_SYNCHRONIZATION_OBJECT = 25 };
void KiTimer2Expired(PKTIMER timer, ULONG64 now);
ULONG ExpCalendarDate(LONG64 filetime, PULONG month, PULONG day);
void ExpInitializeCallbacks(void);
typedef void (NTAPI *WORK_ROUTINE)(PVOID parameter);
typedef struct {
    LIST_ENTRY List;
    WORK_ROUTINE Routine;
    PVOID Parameter;
} WORK_QUEUE_ITEM;

NTSTATUS ExpInitializeWorkQueues(void);
void NTAPI ExQueueWorkItem(WORK_QUEUE_ITEM *item, ULONG type);
void HalMarkProcessorStarted(void);
void KiRunBugCheckCallbacks(void);
NTSTATUS DbgkCheckLiveKernelDumpAvailability(void);
void KiInitializeTimers(void);
void KiClockInterrupt(PKTRAP_FRAME frame);
void KiCatchUpClockTick(void);
ULONG64 KiCatchUpClockTickAt(ULONG64 counter);
ULONG64 KiQueryInterruptTime(void);
ULONG64 KiQueryTickSystemTime(void);
ULONG64 KiQpcFrequency(void);
void KiProgramNextTimer(void);
DECLSPEC_NORETURN void KiTerminateCurrentThread(NTSTATUS status);
void KiInitializeProcess(PKPROCESS process, ULONG64 ttbr0, ULONG64 *pgd, USHORT asid);
void KiAttachProcess(PKPROCESS process);

/* arch/<processor>/context.c: the processor specific half of threads, contexts and user mode entry. */
void KiSwitchAddressSpace(PKPROCESS process);
BOOLEAN KiShouldYield(PKPRCB prcb, PKTHREAD thread);
void MmReapDeferredRoots(void);
void KiSwapContext(PKTHREAD old, PKTHREAD next);
/*
 * called and returns with interrupts masked. arm64 has the kernel lock on both sides. x64 comes without it, and
 * returns with it when an interrupt took it meanwhile.
 */
void KiIdleWait(void);
void KiIdleHaltEnded(PKPRCB prcb, ULONG64 now, BOOLEAN by_request);
void KiInitializeSwitchFrame(PKTHREAD thread, PKSTART_ROUTINE routine, PVOID context);
void KiInitializeUserFrame(PKTRAP_FRAME frame, ULONG64 pc, ULONG64 sp, ULONG64 arg0, ULONG64 arg1, ULONG64 teb);
void KiInitializeUserContext(PCONTEXT context, ULONG64 pc, ULONG64 sp, ULONG64 arg0, ULONG64 arg1, ULONG64 teb);
BOOLEAN KiSetupUserApc(PKTRAP_FRAME frame, PVOID dispatcher, PKNORMAL_ROUTINE routine, PVOID context, PVOID arg1,
                       PVOID arg2);
BOOLEAN KiSetupUserException(PKTRAP_FRAME frame, PVOID dispatcher, PEXCEPTION_RECORD record);
BOOLEAN KiSetupUserCallback(PKTRAP_FRAME frame, const KTRAP_FRAME *trap, PVOID dispatcher, ULONG api,
                            const void *input, ULONG input_length);
void KiDumpTrapFrame(const char *what, const KTRAP_FRAME *frame);
void KiFlushInstructionCache(void);
void KiInitializeProcessorArch(void);
void KiDeliverApcs(KPROCESSOR_MODE mode, PKTRAP_FRAME frame);
static inline BOOLEAN KiHasDeliverableKernelApc(PKTHREAD thread)
{
    if (!thread->KernelApcPending || thread->SpecialApcDisable ||
        IsListEmpty(&thread->ApcListHead[KernelMode]))
        return FALSE;
    PKAPC apc = CONTAINING_RECORD(thread->ApcListHead[KernelMode].Flink, KAPC, ApcListEntry);
    if (!apc->NormalRoutine)
        return TRUE;
    return !thread->KernelApcDisable && !thread->KernelApcInProgress;
}
void PspCheckForSuspendApc(PKTHREAD thread);
NTSTATUS PspWaitForSuspension(PETHREAD thread);
/* every thread of the process but the caller stopped before user mode, or let go again. */
void PspFreezeOtherThreads(PEPROCESS process, BOOLEAN freeze);
BOOLEAN KiInsertQueueApc(PKAPC apc, KPRIORITY increment);
void KeInitializeApc(PKAPC apc, PKTHREAD thread, KAPC_ENVIRONMENT env, PKKERNEL_ROUTINE kernel_routine,
                     PKRUNDOWN_ROUTINE rundown, PKNORMAL_ROUTINE normal, KPROCESSOR_MODE mode, PVOID context);
BOOLEAN KeInsertQueueApc(PKAPC apc, PVOID arg1, PVOID arg2, KPRIORITY increment);
void KiExitToUserMode(PKTRAP_FRAME frame);
void KiSystemService(PKTRAP_FRAME frame);
#ifdef __x86_64__
/* 0 when the service goes the usual way, 1 when it is done without the kernel lock, 2 when it is done and took it. */
ULONG KiFastSystemService(PKTRAP_FRAME frame);
ULONG KiFastUserInterrupt(PKTRAP_FRAME frame);
/* interrupts off: the thread takes the kernel lock and goes on as in any other service, with interrupts on. */
void KiLeaveFastService(PKTHREAD thread);
/* one access to user memory that fails where it would fault, see KiTrapCommon. */
BOOLEAN KiFastReadUser64(const void *address, ULONG64 *value);
BOOLEAN KiFastWriteUser32(void *address, ULONG value);
BOOLEAN KiFastWriteUser64(void *address, ULONG64 value);
/* writes back what is there, as ProbeForWriteLong does. */
BOOLEAN KiFastProbeUser32(void *address);
#endif
NTSTATUS KiUserCallback(ULONG api, PVOID input, ULONG input_length, PVOID *output, PULONG output_length);
NTSTATUS KiCallbackReturn(PVOID result, ULONG result_length, NTSTATUS status);
void KiContextToTrapFrame(const CONTEXT *context, PKTRAP_FRAME frame, ULONG flags, KPROCESSOR_MODE mode);
void KiMergeContext(CONTEXT *to, const CONTEXT *from, ULONG flags);
void KiTrapFrameToContext(const KTRAP_FRAME *frame, CONTEXT *context, ULONG flags);
void KiSetThreadDebug(PKTHREAD thread, const CONTEXT *context);
void KiGetThreadDebug(PKTHREAD thread, CONTEXT *context);
BOOLEAN KiDispatchUserException(PEXCEPTION_RECORD record, PKTRAP_FRAME frame);
NTSTATUS KeRegisterSystemServices(ULONG table, PKSERVICE_DESCRIPTOR services, ULONG count);
void KiRegisterService(ULONG number, PVOID routine, UCHAR stack_args);
NTSTATUS PsWin32ProcessCallout(PEPROCESS process, BOOLEAN initialize);
NTSTATUS PsWin32ThreadCallout(PETHREAD thread, BOOLEAN initialize);
ULONG PsWin32ShutdownProcess(PEPROCESS process, const MX_SHUTDOWN_CONTEXT *context);
/* ps/shutdown.c. */
void PsShutdownInitialize(void);
NTSTATUS PsShutdownSystem(ULONG action, BOOLEAN short_drain);

/* arch/<processor>/cpu.c: boot processor identification. */
void KiReadProcessorIds(void);
BOOLEAN KiQueryHypervisorLeaves(ULONG leaves[][4], ULONG count);
void KiIdentifyToHypervisor(void);
void KiPrepareHypervisor(void);
void KiSetProcessorFeatures(BOOLEAN *features);
PCSTR KiProcessorVendor(void);
ULONG KiProcessorMhz(void);
USHORT KiProcessorModel(void);
USHORT KiProcessorLevel(void);
USHORT KiProcessorRevision(void);
void KiFormatProcessorIdentifier(PWCHAR text, ULONG chars); /* "ARMv8 (64-bit) Family 8 Model...". */
typedef void (*KI_SET_REGISTRY_VALUE)(PCWSTR key, PCWSTR name, ULONG type, const void *data, ULONG length);
void KiSetProcessorRegistryValues(PCWSTR key, KI_SET_REGISTRY_VALUE set); /* the processor's own CentralProcessor values. */
UCHAR KiProcessorSmbiosType(void);
PCSTR KiProcessorSmbiosManufacturer(void);
ULONG64 KiProcessorSmbiosId(void);

/* a cache of a core as the processor describes it. Type is a PROCESSOR_CACHE_TYPE, Shared a cache of the package. */
typedef struct KI_CACHE {
    UCHAR Level, Associativity;
    USHORT LineSize;
    ULONG Size;
    ULONG Type;
    BOOLEAN Shared;
    UCHAR ShareBits; /* the low bits of the apic id that number the processors sharing it; 0 with Shared is everyone. */
} KI_CACHE;
ULONG KiQueryCaches(KI_CACHE *caches, ULONG room);
BOOLEAN KiQueryProcessorControl(ULONG klass, ULONG out[8], PULONG size);
ULONG KiProcessorSmtBits(void); /* the low bits of the apic id that number the threads of a core. */

NTSTATUS ExQueryLogicalProcessors(PVOID info, ULONG length, PULONG returned);
NTSTATUS ExQueryLogicalProcessorsEx(ULONG relationship, PVOID info, ULONG length, PULONG returned);
NTSTATUS ExQueryCpuSets(PVOID info, ULONG length, PULONG returned);

/* user memory access with recovery from faults. */
#define KI_TRY_USER(buf) (KiCurrentThread()->FaultRecovery = &(buf), KiSetJump(&(buf)) == 0)
#define KI_END_TRY_USER() (KiCurrentThread()->FaultRecovery = NULL)
NTSTATUS KiCopyFromUser(void *dst, const void *user_src, SIZE_T length);
/* the fault's status, or an access violation when it was just that. */
NTSTATUS KiFaultResult(void);
void KiApplyFaultStatus(PEXCEPTION_RECORD record);
NTSTATUS KiCopyToUser(void *user_dst, const void *src, SIZE_T length);
BOOLEAN KiIsUserRange(const void *address, SIZE_T length);
NTSTATUS KiCaptureUnicodeString(PUNICODE_STRING kernel_copy, PCUNICODE_STRING user_string);
NTSTATUS KiCaptureUnicodeStringBuffered(PUNICODE_STRING copy, PCUNICODE_STRING src, PWSTR storage, SIZE_T bytes);
NTSTATUS ObCaptureObjectAttributesBuffered(POBJECT_ATTRIBUTES user, POBJECT_ATTRIBUTES copy, PUNICODE_STRING name,
                                           PWSTR storage, SIZE_T bytes);
/* captures the buffer of a string whose descriptor is already in kernel memory. */
NTSTATUS KiCaptureUnicodeStringValue(PUNICODE_STRING kernel_copy, UNICODE_STRING string);
NTSTATUS KiProbeReturnLength(PULONG returned);
NTSTATUS KiProbeQueryBuffer(PVOID info, ULONG length, ULONG alignment, BOOLEAN range);
void KiFreeCapturedString(PUNICODE_STRING s);

typedef enum _KI_CLOCK {
    KI_CLOCK_TICK_HNS = 156250, /* 15.625 ms, the Windows default. */
} KI_CLOCK;

/* ------------------------------------------------------------------ mm */

#define MM_PFN_FREE 0x1
#define MM_PFN_ALLOCATED 0x2
#define MM_PFN_PAGE_TABLE 0x4
#define MM_PFN_POOL 0x8
#define MM_PFN_RESERVED 0x10
#define MM_PFN_DISCARDED 0x20 /* free block head already handed back to the host. */

typedef struct _MMPFN {
    LIST_ENTRY ListEntry;
    ULONG Flags;
    UCHAR Order;
    UCHAR Pad[3];
    volatile LONG RefCount;
    ULONG ShareCount;
} MMPFN, *PMMPFN;

typedef enum _MI_VAD_TYPE {
    MiVadPrivate,
    MiVadMapped,
    MiVadImage,
    MiVadShared, /* kernel provided shared memory, such as the desktop heap. */
} MI_VAD_TYPE;

struct _SECTION;

/* MMVAD.Flags. */
#define MM_VAD_PLACEHOLDER 0x1 /* a reservation holding nothing, to be replaced by an allocation or a view. */
#define MM_VAD_REPLACED 0x2    /* replaced a placeholder, so it can become one again. */
#define MM_VAD_WRITE_WATCH 0x4 /* pages written since the last reset are tracked. */
#define MM_VAD_RELOCATED 0x8        /* an image view away from its base: pages are relocated on first touch. */
#define MM_VAD_RELOCATED_SHARED 0x10 /* the relocated pages are the section's, shared by views at the same base. */

typedef struct _MMVAD {
    ULONG_PTR StartVa;
    ULONG_PTR EndVa; /* exclusive. */
    ULONG Type;
    ULONG InitialProtect;
    struct _SECTION *Section;
    ULONG64 SectionOffset;
    ULONG Flags;
    LONG64 RelocDelta; /* MM_VAD_RELOCATED: distance from the preferred base. */
    ULONG64 SectionViewId; /* identifies a syscall's view across unlocked copy-out. */
} MMVAD, *PMMVAD;

typedef struct _MMVAD_SPAN {
    ULONG_PTR Start;
    ULONG_PTR End;
} MMVAD_SPAN;

/*
 * vads sorted by address in two parallel arrays: lookup is a binary search and free space search scans
 * a dense array of ranges. inserting moves the tail, which is cheap even for the thousands of vads a
 * browser makes.
 */
typedef struct _MMADDRESS_SPACE {
    MMVAD_SPAN *Spans;
    PMMVAD *Vads;
    ULONG VadCount;
    ULONG VadCapacity;
    PMMVAD Hint;
    FAST_MUTEX Lock;
    ULONG64 *Root; /* physmap pointer to the l0 table. */
    ULONG64 RootPhys;
    USHORT Asid;
    SIZE_T CommittedPages;       /* private pages backed by memory, the working set. */
    SIZE_T PeakCommittedPages;
    SIZE_T CommitCharge;         /* private pages committed, backed or not. */
    SIZE_T PeakCommitCharge;
    SIZE_T PeakVirtualSize;
    SIZE_T PageFaults;
    ULONG_PTR AllocationLimit;
    ULONG_PTR NextTebLimit;      /* exclusive top-down limit for the next native TEB, under Lock. */
    ULONG64 NextSectionViewId;   /* section view identities, assigned under Lock. */
    ULONG_PTR LastFaultEnd[8]; /* ends of recent demand zero windows, to spot sequential touching by several threads. */
    ULONG NextFaultStream;
    /* counts lock-free faults in progress. the Lock holder sets the writer bit and waits for them to leave. */
    volatile ULONG FaultGate;
    MIME_CODE_LOG *CodeLog; /* the written code pages xta64 reads, see MIME_VM_CODE_WATCH. */
    ULONG64 CodeLogPage;
    ULONG_PTR CodeLogVa;
} MMADDRESS_SPACE, *PMMADDRESS_SPACE;

#define MI_GATE_WRITER 0x80000000u
#define MI_GATE_READER 1u

/*
 * every change to an address space's vads and tables happens under this lock, and so does every fault
 * except the plain ones MmFastFault resolves while the gate's writer bit is clear.
 */
FORCEINLINE void MiLockAddressSpace(PMMADDRESS_SPACE as)
{
    ExAcquireFastMutex(&as->Lock);
    __atomic_fetch_or(&as->FaultGate, MI_GATE_WRITER, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&as->FaultGate, __ATOMIC_ACQUIRE) & ~MI_GATE_WRITER)
        KiPause();
}

FORCEINLINE void MiUnlockAddressSpace(PMMADDRESS_SPACE as)
{
    __atomic_fetch_and(&as->FaultGate, ~MI_GATE_WRITER, __ATOMIC_RELEASE);
    ExReleaseFastMutex(&as->Lock);
}

BOOLEAN MmFastFault(ULONG_PTR va, BOOLEAN write, BOOLEAN execute);
BOOLEAN MmFastQueryVirtual(PEPROCESS process, PVOID base, PMEMORY_BASIC_INFORMATION info);

/* user mode faults by how they were resolved, for the thread dump. */
typedef struct DECLSPEC_ALIGN(64) _MM_FAULT_STATS {
    ULONG64 Fast;     /* without the kernel lock. */
    ULONG64 Gated;    /* turned away because the address space was being changed. */
    ULONG64 Rejected; /* not a fault the fast path handles. */
    ULONG64 Slow;     /* resolved or refused by MmAccessFault. */
} MM_FAULT_STATS;
extern MM_FAULT_STATS MmFaultStats[MAXIMUM_PROCESSORS];

typedef struct _MI_IMAGE_INFO {
    ULONG_PTR ImageBase; /* preferred. */
    ULONG SizeOfImage;
    ULONG EntryPoint;
    ULONG SizeOfHeaders;
    USHORT Machine;
    USHORT Subsystem;
    USHORT SubsystemMajor;
    USHORT SubsystemMinor;
    USHORT DllCharacteristics;
    USHORT Characteristics;
    ULONG64 StackReserve;
    ULONG64 StackCommit;
    BOOLEAN Relocatable;
    BOOLEAN ContainsCode;
} MI_IMAGE_INFO;


#define MI_SECTION_PHYSICAL 0x00000001 /* Flags: the pages belong to the creator. */
#define MI_SECTION_SHARE_SOURCE 0x00000002 /* Flags: read-only data section whose pages are the file's own. */
#define MI_SECTION_WRITABLE_WINDOW 0x00000004 /* Flags: the pages are the file's own and views write them, see IoGetFileWindowEx. */
#define MI_SECTION_WRITE_BACK 0x00000008 /* Flags: the pages are a copy of a file that views write, see MiSectionWriteBack. */
#define MI_SECTION_WRITE_COMBINE 0x00000010 /* Flags: physical device pages mapped write combining. */
#define MI_SECTION_INTERNAL_FLAGS (MI_SECTION_PHYSICAL | MI_SECTION_SHARE_SOURCE | MI_SECTION_WRITABLE_WINDOW | \
                                   MI_SECTION_WRITE_BACK | MI_SECTION_WRITE_COMBINE)

typedef struct _SECTION {
    ULONG Flags;   /* SEC_IMAGE, SEC_COMMIT, ... */
    ULONG Protect; /* maximum protection of views. */
    ULONG64 Size;
    ULONG PageCount;
    ULONG InitialPageCount;
    ULONG64 *Pages;       /* physical address of initial prototype pages [0..InitialPageCount). */
    ULONG64 *volatile *GrowPages;  /* sparse directory of extended prototype pages beyond InitialPageCount. */
    ULONG64 *volatile *GrowHashes; /* sparse directory of PageHash chunks beyond InitialPageCount. */
    UCHAR *PageProtect;   /* image sections: protection per page. */
    PVOID SystemVa;       /* kernel mapping when mapped in system space. */
    PFILE_OBJECT File;
    UNICODE_STRING FileName;
    MI_IMAGE_INFO Image;
    ULONG RelocRva;
    ULONG RelocSize;
    ULONG64 SourcePa;   /* read-only file data the pages are built from: rom or host window. */
    ULONG64 SourceSize; /* file bytes at SourcePa. */
    PVOID SourceRef;    /* the window reference, see IoGetFileWindow. */
    LIST_ENTRY WindowLinks; /* links sections on a host window, see mm/winlost.c. empty when not on one. */
    volatile ULONG64 LostBegin, LostEnd; /* window pages the host took away, as guest physical addresses. */
    /*
     * images: per page, the offset of the relocation block that fixes it, flagged when the previous
     * page's block reaches into it. built with the first view away from the base.
     */
    ULONG *RelocIndex;
    ULONG RelocIndexState; /* 0 not tried, 1 built, 2 the table is one the index cannot describe. */
    KSPIN_LOCK RelocLock;  /* serializes publication of the index and the shared page cache. */
    _Atomic(ULONG_PTR) RelocBase; /* publishes RelocPages and identifies the one shared relocation base. */
    ULONG64 *RelocPages;   /* immutable array pointer after publication, pages built on touch. */
    LIST_ENTRY ImageLinks; /* file images: hash bucket chain of images processes share. */
    BOOLEAN ImageHashed;
    BOOLEAN RomUserImage; /* the image source is the exact immutable OS ROM entry. */
    struct _SECTION *WriteBackReserve; /* preallocated owner for dirty pages after final release */
    BOOLEAN WriteBackRetired;
    ULONG64 *PageHash;     /* MI_SECTION_WRITE_BACK: a hash of each page as the file has it. */
    LIST_ENTRY WriteBackLinks; /* MI_SECTION_WRITE_BACK: among the sections reads and writes of their file look at. */
    /*
     * SEC_RESERVE pagefile sections: one byte per page, set when VirtualAlloc(MEM_COMMIT) commits the page
     * in a view. The pages belong to the section and stay committed when that view goes away, as on windows.
     */
    UCHAR *ReserveCommit;
    UCHAR *volatile *GrowReserveCommit;
    ULONG FileVolume;      /* a data section of a host file: what names the file, see IoFileIdentity. */
    ULONG64 FileId;
    /*
     * a section of the file's own pages, once views write a copy of the file: its views show the pages of the copy,
     * as every section of a file shows the same pages on windows. referenced.
     */
    struct _SECTION *volatile Redirect;
} SECTION, *PSECTION;

/* mm/winlost.c: the sections that show a file's own pages show those of the copy from now on. */
void MmWindowRedirect(ULONG volume, ULONG64 file_id, PSECTION copy);

/* writes the pages of the range that views changed to the file of a MI_SECTION_WRITE_BACK section. */
NTSTATUS MiSectionWriteBack(PSECTION s, ULONG64 offset, ULONG64 length);
/*
 * a file that views write a copy of stays one with its handles: before a read or a write of the file its views'
 * changes in the range reach the file, and after a write the views see what was written.
 */
extern volatile LONG MmWriteBackSections;
NTSTATUS MmSyncMappedFile(ULONG volume, ULONG64 file_id, ULONG64 offset, ULONG64 length);
NTSTATUS MmFlushMappedFile(ULONG volume, ULONG64 file_id, ULONG64 offset, ULONG64 length, PULONG_PTR written);
NTSTATUS MmFlushMappedVolume(ULONG volume);
NTSTATUS MmFlushAllMappedFiles(void);
/* io/mimefs.c: what names a host file whatever handle opened it, false for a file that is not one. */
BOOLEAN IoFileIdentity(PFILE_OBJECT file, PULONG volume, PULONG64 file_id);

ULONG64 MiSectionPage(PSECTION s, ULONG index);
NTSTATUS MiExtendSectionForView(PSECTION s, ULONG64 needed_size);
/* what the first touch of a view page maps. shared says the page belongs to the section. */
BOOLEAN MiSectionFaultPage(PMMVAD vad, ULONG_PTR page, ULONG protect, ULONG64 *pa, BOOLEAN *shared);
/* the page a view would map without building or copying anything, or 0. */
ULONG64 MiSectionReadyPage(PMMVAD vad, ULONG64 index, ULONG protect);
ULONG64 MiSectionSwPte(ULONG protect);
/* the prototype page slot of a section, for prefaulting pages ahead of a writer. */
ULONG64 *MiSectionPageSlot(PSECTION s, ULONG index);
/* SEC_RESERVE pagefile sections: pages a view committed stay committed in every later view. */
BOOLEAN MiSectionPageCommitted(PSECTION s, ULONG index);
void MiSectionCommitPages(PSECTION s, ULONG first, ULONG count);

/* winlost.c: file window pages the host took away. */
#define MmWindowPageLost(s, pa) ((pa) >= __atomic_load_n(&(s)->LostBegin, __ATOMIC_ACQUIRE) && (pa) < __atomic_load_n(&(s)->LostEnd, __ATOMIC_ACQUIRE))
void MmWindowSectionAttach(PSECTION s);
void MmWindowSectionDetach(PSECTION s);
void MmWindowLostInitialize(void);
void MmTrimInitialize(void);
void MmTrimInterrupt(void); /* the host asked for memory back or no longer does, see mm/trim.c. */
void MmWindowLostInterrupt(void);
void MmWindowLostFault(void);
void FsCacheWindowLost(ULONG64 ipa, ULONG64 end);
ULONG64 MiSectionPteAttrs(PSECTION s, ULONG protect, ULONG64 pa, BOOLEAN shared);

void MmInitialize(MimeBootInfo *boot);
void MmInitializePhase1(void);
ULONG64 MmAllocatePage(void);           /* zeroed. returns the physical address, 0 on failure. */
ULONG64 MmAllocatePageNoZero(void);
void MmFreePage(ULONG64 pa);
void MmFreePages(const ULONG64 *pages, ULONG count);
void MmFreePagesQuiet(const ULONG64 *pages, ULONG count);
void MmFreeZeroedPagesQuiet(const ULONG64 *pages, ULONG count);
#define MM_BATCH_PAGES 16
ULONG MmAllocateZeroedPages(ULONG count, ULONG64 *pages, BOOLEAN write); /* up to MM_BATCH_PAGES, returns how many. */
ULONG64 MmAllocateContiguous(SIZE_T pages); /* zeroed run. */
void MmFreeContiguous(ULONG64 pa, SIZE_T pages);
PMMPFN MiGetPfn(ULONG64 pa);
BOOLEAN MiReferenceMdlPage(ULONG64 pa);
NTSTATUS MiProbeAndLockMdl(PMDL mdl, KPROCESSOR_MODE mode, LOCK_OPERATION operation);
SIZE_T MmGetFreePages(void);
/* free pages a program could have now, counting only what the host would back of the memory it holds nothing for. */
SIZE_T MmGetAvailablePages(void);
void MiAddResident(LONG64 pages); /* private pages of processes that memory backs, for the commit figures. */
SIZE_T MmGetUnbackablePages(void);
ULONG64 MmGetAllocationFailures(void);
void MmReturnCredit(void);
void MmDiscardIdle(void); /* idle loop, interrupts disabled: hands freed memory back to the host. */
BOOLEAN MmDiscardIdleDue(void); /* whether MmDiscardIdle has work, asked without the kernel lock. */
BOOLEAN MmDiscardBatchDue(void); /* whether background trim should hand back a batch of freed blocks. */
void MmDiscardBatchUnlocked(void); /* called from trim worker without holding address-space or kernel locks. */
ULONG64 MmReleaseFreeMemory(void); /* a trim: every free page to the host, returns the bytes it dropped. */
SIZE_T MmFreedSinceSweep(void);    /* pages freed since every free page was last handed back. */
ULONG64 MmGetReleasedBytes(void);  /* the total of what the host dropped since boot. */
SIZE_T MmGetTotalPages(void);

ULONG64 *MiWalk(ULONG64 *root, ULONG_PTR va, BOOLEAN create, int level);
BOOLEAN MiMapPage(ULONG64 *root, ULONG_PTR va, ULONG64 pa, ULONG64 attrs);
ULONG64 MiUnmapPage(ULONG64 *root, ULONG_PTR va, USHORT asid);
ULONG64 MiReadPte(ULONG64 *root, ULONG_PTR va);
void MiWritePte(ULONG64 *root, ULONG_PTR va, ULONG64 pte, USHORT asid);
void MiFlushTlbPage(ULONG_PTR va, USHORT asid, BOOLEAN global);
void MiFlushTlbRange(ULONG_PTR va, SIZE_T pages, USHORT asid);
void MiRewritePtes(ULONG64 *pte, ULONG_PTR va, SIZE_T count, const ULONG64 *values, USHORT asid);
void MiClearPtes(ULONG64 *pte, ULONG_PTR va, SIZE_T count, USHORT asid, ULONG64 *old);
void MiRewritePtesNoFlush(ULONG64 *pte, ULONG_PTR va, SIZE_T count, const ULONG64 *values, USHORT asid,
                          ULONG_PTR *flush_start, ULONG_PTR *flush_end);
void MiClearPtesNoFlush(ULONG64 *pte, ULONG_PTR va, SIZE_T count, ULONG64 *old,
                        ULONG_PTR *flush_start, ULONG_PTR *flush_end);
void MiUnmapSystemPages(PVOID base, SIZE_T pages, BOOLEAN release);
void MiUpgradePte(ULONG64 *root, ULONG_PTR va, ULONG64 value, USHORT asid);
void MiFlushTlbAsid(USHORT asid);
void MiFlushTlbAll(void);
ULONG64 MiProtectToPte(ULONG protect, BOOLEAN user);
ULONG MiPteToProtect(ULONG64 pte);
ULONG64 *MiKernelRoot(void);
ULONG64 MiCreateSystemRoot(void);
void MiInitializeProcessRoot(ULONG64 *root);
ULONG64 MiDirectoryTableBase(PMMADDRESS_SPACE as);

PVOID MmAllocateSystemVa(SIZE_T pages);
void MmFreeSystemVa(PVOID va, SIZE_T pages);
PVOID MmMapPagesInSystem(const ULONG64 *pages, SIZE_T count, ULONG64 attrs);
/*
 * the room of a kernel stack is reserved at once and mapped from the top as it is used: size bytes now, the rest as nested
 * user mode callbacks need it. limit is the lowest mapped address, top the stack's top.
 */
PVOID MmAllocateKernelStack(SIZE_T size, SIZE_T reserve, PVOID *limit, PVOID *top);
BOOLEAN MmGrowKernelStack(PKTHREAD thread, SIZE_T bytes);
void MmFreeKernelStack(PVOID allocation, PVOID limit, SIZE_T reserve);
void MmDrainKernelStackCache(void);

void ExInitializePool(void);
SIZE_T ExQueryPoolUsage(void);
SIZE_T MiLargePoolCapacity(PVOID buffer);

/* the verifying pool, kernel option verify-pool, see mm/specpool.c. */
extern BOOLEAN MmVerifyPool;
extern BOOLEAN MmVerifyPoolFill;
PVOID MiSpecialPoolAllocate(SIZE_T size, ULONG tag, BOOLEAN zero, PVOID caller);
void MiSpecialPoolFree(PVOID block, ULONG tag, PVOID caller);
BOOLEAN MiSpecialPoolContains(PVOID block);
SIZE_T MiSpecialPoolCapacity(PVOID block);
ULONG MiSpecialPoolSweep(BOOLEAN fatal);
void MiSpecialPoolBugCheckReport(void);
void MiSpecialPoolFault(ULONG_PTR address, ULONG error, ULONG_PTR rip);
void MiSpecialPoolQuery(MIME_POOL_INFORMATION *out);
NTSTATUS MiSpecialPoolSelfTest(ULONG operation);
BOOLEAN MiIsCodeAddress(ULONG_PTR address);
void MiDescribeCodeAddress(ULONG_PTR address, char *out, SIZE_T size);

NTSTATUS MmCreateAddressSpace(PMMADDRESS_SPACE as);
void MmDeleteAddressSpace(PMMADDRESS_SPACE as);
void MmFreeAddressSpaceRoot(PMMADDRESS_SPACE as);
PMMVAD MiFindVad(PMMADDRESS_SPACE as, ULONG_PTR va);
NTSTATUS MiInsertVad(PMMADDRESS_SPACE as, PMMVAD vad);
NTSTATUS MiFindFreeRange(PMMADDRESS_SPACE as, SIZE_T size, ULONG_PTR alignment, BOOLEAN top_down,
                         ULONG_PTR *out);
NTSTATUS MiFindFreeRangeEx(PMMADDRESS_SPACE as, SIZE_T size, ULONG_PTR alignment, ULONG_PTR lowest,
                           ULONG_PTR highest, BOOLEAN top_down, ULONG_PTR *out);
BOOLEAN MiRangeIsFree(PMMADDRESS_SPACE as, ULONG_PTR start, ULONG_PTR end);
void MiRemoveVad(PMMADDRESS_SPACE as, PMMVAD vad);
/* what an allocation's or view's extended parameters ask for. */
typedef struct _MI_EXTENDED {
    ULONG_PTR Lowest;
    ULONG_PTR Highest;
    ULONG_PTR Alignment;
    ULONG Node; /* the preferred node plus one, or 0. */
    ULONG Present; /* one bit per parameter type given. */
    ULONG64 Attributes;
    HANDLE Partition;
    HANDLE PhysicalHandle;
    USHORT Machine;
} MI_EXTENDED;

BOOLEAN MiProtectionIsValid(ULONG protect);
NTSTATUS MiCaptureExtendedParameters(const MEM_EXTENDED_PARAMETER *parameters, ULONG count, ULONG allowed,
                                     BOOLEAN user, BOOLEAN wow32, MI_EXTENDED *out);
NTSTATUS MiAllocateVirtualEx(PEPROCESS process, PVOID *base, SIZE_T *size, ULONG type, ULONG protect,
                             ULONG_PTR zero_bits, const MI_EXTENDED *extended);
ULONG MmQueryVmCounters(PEPROCESS process, PVOID out, ULONG length);
SIZE_T MmGetCommittedPages(void);
SIZE_T MmGetPeakCommittedPages(void);
SIZE_T MmGetCommitLimitPages(void);
NTSTATUS MiAllocateVirtual(PEPROCESS process, PVOID *base, SIZE_T *size, ULONG type, ULONG protect);
NTSTATUS MiCommitSectionView(PEPROCESS process, PVOID *base, SIZE_T *size, ULONG protect, ULONG64 view_id);
NTSTATUS MiAllocateNativeTeb(PEPROCESS process, PVOID *base, SIZE_T *size);
NTSTATUS MiFreeVirtual(PEPROCESS process, PVOID *base, SIZE_T *size, ULONG type);
NTSTATUS MiProtectVirtual(PEPROCESS process, PVOID *base, SIZE_T *size, ULONG protect, PULONG old);
NTSTATUS MiQueryVirtual(PEPROCESS process, PVOID base, PMEMORY_BASIC_INFORMATION info);
NTSTATUS MiReadUserMemory(void *dest, const void *source, SIZE_T length);
BOOLEAN MmAccessFault(ULONG_PTR va, BOOLEAN write, BOOLEAN execute, KPROCESSOR_MODE mode);
NTSTATUS MiCreateImageSection(PFILE_OBJECT file, PSECTION *out);
NTSTATUS MiCreateDataSection(PFILE_OBJECT file, ULONG64 size, ULONG protect, ULONG flags, PSECTION *out);
NTSTATUS MiMapViewOfSection(PSECTION section, PEPROCESS process, PVOID *base, ULONG64 offset, SIZE_T *view_size,
                            ULONG protect, ULONG allocation_type);
NTSTATUS MiMapViewOfSectionEx(PSECTION section, PEPROCESS process, PVOID *base, ULONG64 offset, SIZE_T *view_size,
                              ULONG protect, ULONG allocation_type, ULONG_PTR zero_bits, const MI_EXTENDED *ext);
NTSTATUS MiUnmapViewOfSection(PEPROCESS process, PVOID base);
NTSTATUS MiUnmapViewOfSectionEx(PEPROCESS process, PVOID base, ULONG flags);
SIZE_T MiReleasePages(PMMADDRESS_SPACE as, ULONG_PTR start, ULONG_PTR end);
void MiSwapVad(PMMADDRESS_SPACE as, PMMVAD old, PMMVAD fresh);
NTSTATUS MiZeroBitsHighest(ULONG_PTR zero_bits, ULONG_PTR *highest);
NTSTATUS MiParseImageHeaders(const void *headers, SIZE_T length, MI_IMAGE_INFO *info);
ULONG MiImageRawSize(const IMAGE_NT_HEADERS64 *nt, const IMAGE_SECTION_HEADER *sec);
BOOLEAN MiImageIsPortableIl(PSECTION s);
/* the record of a loaded kernel image, in windows' layout, which drivers read through DriverSection. */
typedef struct _KLDR_DATA_TABLE_ENTRY {
    LIST_ENTRY InLoadOrderLinks;
    PVOID ExceptionTable;
    ULONG ExceptionTableSize;
    PVOID GpValue;
    PVOID NonPagedDebugInfo;
    PVOID DllBase;
    PVOID EntryPoint;
    ULONG SizeOfImage;
    UNICODE_STRING FullDllName;
    UNICODE_STRING BaseDllName;
    ULONG Flags;
    USHORT LoadCount;
    USHORT SignatureInfo;
    PVOID SectionPointer;
    ULONG CheckSum;
    ULONG CoverageSectionSize;
    PVOID CoverageSection;
    PVOID LoadedImports;
    PVOID Spare;
    ULONG SizeOfImageNotRounded;
    ULONG TimeDateStamp;
} KLDR_DATA_TABLE_ENTRY, *PKLDR_DATA_TABLE_ENTRY;
MIME_FIELD_AT(KLDR_DATA_TABLE_ENTRY, DllBase, 0x30);
MIME_FIELD_AT(KLDR_DATA_TABLE_ENTRY, FullDllName, 0x48);
MIME_FIELD_AT(KLDR_DATA_TABLE_ENTRY, Flags, 0x68);
MIME_FIELD_AT(KLDR_DATA_TABLE_ENTRY, SectionPointer, 0x70);
MIME_FIELD_AT(KLDR_DATA_TABLE_ENTRY, TimeDateStamp, 0x9C);
MIME_STATIC_ASSERT(sizeof(KLDR_DATA_TABLE_ENTRY) == 0xA0, "KLDR_DATA_TABLE_ENTRY");

extern LIST_ENTRY PsLoadedModuleList;
extern BOOLEAN MiTraceRoutines;
void MiInitializeLoadedModules(void);
ULONG SepImageIntegrityOptions(void);
BOOLEAN MiVerifiedCallbackAddress(PVOID address);
void MiDisableDriverCallbacks(PKLDR_DATA_TABLE_ENTRY module);
void ObpDrainImageCallbacks(PKLDR_DATA_TABLE_ENTRY module);
PKLDR_DATA_TABLE_ENTRY MiKernelModule(void);
PKLDR_DATA_TABLE_ENTRY MiLookupModule(ULONG_PTR address);
NTSTATUS MiLoadBootWin32k(PKLDR_DATA_TABLE_ENTRY *out);
NTSTATUS MmLoadSystemImage(PCUNICODE_STRING path, PKLDR_DATA_TABLE_ENTRY *out);
NTSTATUS IopCreateDriverObject(PCUNICODE_STRING name, PCUNICODE_STRING registry, PCUNICODE_STRING service,
                               PKLDR_DATA_TABLE_ENTRY module, PDRIVER_OBJECT *out);
void IopDeleteDriverObject(PVOID object);
void IopInitializePnpTree(void);
NTSTATUS NTAPI IoOpenDeviceRegistryKey(PDEVICE_OBJECT device, ULONG type, ACCESS_MASK access, PHANDLE key);
NTSTATUS NTAPI IoGetDeviceProperty(PDEVICE_OBJECT device, DEVICE_REGISTRY_PROPERTY property, ULONG length, PVOID buffer,
                                  PULONG result);
NTSTATUS IopPnpGetDeviceProperty(PDEVICE_OBJECT pdo, ULONG property, ULONG length, PVOID buffer, PULONG result);
PVOID IopDeviceGetPnpNode(PDEVICE_OBJECT device);
void IopDeviceSetPnpNode(PDEVICE_OBJECT device, PVOID node);
void IopPnpDetachDeviceNode(PDEVICE_OBJECT device);
struct FX_DEVICE;
NTSTATUS IopPnpRegisterPowerFramework(PDEVICE_OBJECT endpoint, struct FX_DEVICE *device);
NTSTATUS PopPublishFxDevice(struct FX_DEVICE *device);
void PopRemoveFxEndpoint(PDEVICE_OBJECT endpoint);
BOOLEAN IopPdoStarted(PDEVICE_OBJECT device);
BOOLEAN IopDeviceDeleting(PDEVICE_OBJECT device);
typedef NTSTATUS (*IOP_POWER_READBACK)(PDEVICE_OBJECT device, DEVICE_POWER_STATE *state);
void IopSetDevicePowerReadback(PDEVICE_OBJECT device, IOP_POWER_READBACK readback);
BOOLEAN IopHasDevicePowerReadback(PDEVICE_OBJECT device);
NTSTATUS IopReadDevicePowerState(PDEVICE_OBJECT device, DEVICE_POWER_STATE *state);
void PopDrainFxDriver(PDRIVER_OBJECT driver);
BOOLEAN PopCanUnloadDriver(PDRIVER_OBJECT driver);
BOOLEAN PopPowerIrpsActive(PDRIVER_OBJECT driver);
NTSTATUS IopReferencePowerStack(PDEVICE_OBJECT device, PDEVICE_OBJECT top, PDEVICE_OBJECT *stack,
                                ULONG capacity, PULONG count);
typedef struct IOP_STACK_REFERENCE IOP_STACK_REFERENCE;
NTSTATUS IopHoldDeviceStack(PDEVICE_OBJECT base, PDEVICE_OBJECT top, IOP_STACK_REFERENCE **held);
void IopDropDeviceStack(IOP_STACK_REFERENCE *held);
BOOLEAN IopDriverStackBusy(PDRIVER_OBJECT driver);
void IopInitializeWmi(void);
void FsRtlpFreeFileObjectExtension(PFILE_OBJECT file);
void IopDrainWmiDriver(PDRIVER_OBJECT driver);
BOOLEAN KiDispatchKernelTrap(struct _KTRAP_FRAME *frame);
BOOLEAN KiDispatchKernelDebugTrap(struct _KTRAP_FRAME *frame, const ULONG64 dr[6]);
NTSTATUS NTAPI IopInvalidDeviceRequest(PDEVICE_OBJECT device, PIRP irp);

void MmUnloadSystemImage(PKLDR_DATA_TABLE_ENTRY module);
typedef void (*MI_SYSTEM_IMAGE_CALLBACK)(PVOID context, ULONG index, PVOID base, SIZE_T size, PCUNICODE_STRING name);
ULONG MiEnumerateSystemImages(MI_SYSTEM_IMAGE_CALLBACK callback, PVOID context);
PVOID MiFindKernelExport(PVOID image_base, const char *name);
PVOID MiFindModuleExport(const char *module, const char *name);
NTSTATUS MiReadFileBytes(PFILE_OBJECT file, ULONG64 offset, PVOID buffer, ULONG length, PULONG read);

/* ------------------------------------------------------------------ ob */

typedef struct _OBJECT_TYPE {
    UNICODE_STRING Name;
    WCHAR NameBuffer[32];
    OBJECT_TYPE_INITIALIZER Init;
    ULONG Index;
    volatile LONG TotalObjects;
    volatile LONG TotalHandles;
} OBJECT_TYPE;

/* replaces the generic rights in a mask with the type's own. */
ACCESS_MASK ObMapGenericAccess(POBJECT_TYPE type, ACCESS_MASK mask);
NTSTATUS ObQueryAllTypesInformation(PVOID info, ULONG length, PULONG returned);

typedef struct _OBJECT_HEADER {
    volatile LONG_PTR PointerCount;
    volatile LONG_PTR HandleCount;
    POBJECT_TYPE Type;
    struct _OBJECT_DIRECTORY *Directory;
    UNICODE_STRING Name;
    ULONG Flags;
    ULONG Pad;
    ULONG64 Reserved;
} OBJECT_HEADER;
MIME_STATIC_ASSERT(sizeof(OBJECT_HEADER) == 64, "OBJECT_HEADER");

#define OB_FLAG_PERMANENT 0x1
#define OB_FLAG_KERNEL 0x2
#define OB_FLAG_SD_PENDING 0x4 /* created, no security descriptor assigned yet. */
#define OB_FLAG_BOOT 0x8       /* put in the namespace by the kernel, so it gets the descriptor of the system's own objects. */

#define OBJECT_TO_HEADER(o) ((OBJECT_HEADER *)((PUCHAR)(o) - sizeof(OBJECT_HEADER)))
#define HEADER_TO_OBJECT(h) ((PVOID)((PUCHAR)(h) + sizeof(OBJECT_HEADER)))

#define OB_DIRECTORY_BUCKETS 37

typedef struct _OBJECT_DIRECTORY_ENTRY {
    struct _OBJECT_DIRECTORY_ENTRY *Next;
    PVOID Object;
} OBJECT_DIRECTORY_ENTRY;

typedef struct _OBJECT_DIRECTORY {
    OBJECT_DIRECTORY_ENTRY *Buckets[OB_DIRECTORY_BUCKETS];
} OBJECT_DIRECTORY, *POBJECT_DIRECTORY;

typedef struct _OBJECT_SYMBOLIC_LINK {
    UNICODE_STRING Target;
} OBJECT_SYMBOLIC_LINK, *POBJECT_SYMBOLIC_LINK;

typedef struct _HANDLE_TABLE_ENTRY {
    PVOID Object; /* object body. */
    ACCESS_MASK GrantedAccess;
    ULONG Attributes;
} HANDLE_TABLE_ENTRY, *PHANDLE_TABLE_ENTRY;

typedef struct _HANDLE_TABLE {
    PHANDLE_TABLE_ENTRY Entries;
    ULONG Capacity;
    ULONG Count;
    ULONG FirstFree;
    KSPIN_LOCK Lock;
} HANDLE_TABLE, *PHANDLE_TABLE;

/*
 * a real lock, held with interrupts off for a few instructions: the services that run without the kernel lock
 * look their handles up under it. nothing is waited for with it held.
 */
FORCEINLINE ULONG64 ObLockHandleTable(PHANDLE_TABLE table)
{
    ULONG64 state = KiDisableInterrupts();
    while (__atomic_exchange_n(&table->Lock, 1, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&table->Lock, __ATOMIC_RELAXED))
            KiPause();
    return state;
}

FORCEINLINE void ObUnlockHandleTable(PHANDLE_TABLE table, ULONG64 state)
{
    __atomic_store_n(&table->Lock, 0, __ATOMIC_RELEASE);
    KiRestoreInterrupts(state);
}

extern POBJECT_TYPE ObDirectoryType;
extern POBJECT_TYPE ObSymbolicLinkType;
extern POBJECT_TYPE ObTypeType;
extern POBJECT_DIRECTORY ObRootDirectory;

void ObInitialize(void);
void ObpInitializeSecurity(void);
void ObpFreeSecurity(PVOID header);

/*
 * kernel copies of security descriptors, always self relative and shared by reference count: an object's,
 * the stored one of a file or key, a token's default. a blob never changes once made.
 */
typedef struct _SD_BLOB {
    volatile LONG Refs;
    ULONG Length;
    ULONG64 Serial; /* unique per blob, so a result cached for one blob never matches another. */
    UCHAR Data[1];
} SD_BLOB;

#define SD_MAX_LENGTH 0x10000
#define ACCESS_SYSTEM_SECURITY 0x01000000

/* the rights an object's type grants for generic read, write, execute and all. */
typedef const ULONG *SD_MAPPING;

SD_BLOB *SeSdAllocate(ULONG length);
SD_BLOB *SeSdReference(SD_BLOB *sd);
void SeSdDereference(SD_BLOB *sd);
/* checks a caller's descriptor, absolute or self relative. fails with STATUS_INVALID_SECURITY_DESCR. */
NTSTATUS SeSdCapture(const void *descriptor, KPROCESSOR_MODE mode, SD_BLOB **out);
/* the bytes must be a valid self relative descriptor. */
NTSTATUS SeSdFromBytes(const void *descriptor, ULONG length, SD_BLOB **out);
/* the descriptor a new object of the calling thread gets from its parent and its creator, both optional. */
NTSTATUS SeSdAssign(const SD_BLOB *parent, const SD_BLOB *creator, SD_MAPPING mapping, BOOLEAN container,
                    KPROCESSOR_MODE mode, SD_BLOB **out);
ULONG SeSdIntegrityLevel(const SD_BLOB *sd);
ULONG64 SeSessionTokenStamp(void);
NTSTATUS SeSdAddInheritedLabel(SD_BLOB *sd, ULONG rid, SD_BLOB **out);
/* a child as the machine's user would have made it, which is how an untouched file or key shows. */
NTSTATUS SeSdDerive(const SD_BLOB *parent, SD_MAPPING mapping, BOOLEAN container, SD_BLOB **out);
/* whether the calling thread creates objects the way the machine's user does, with nothing to record. */
BOOLEAN SeSdSubjectIsDefault(void);
/* the descriptor with no creator or parent input, cached per token. */
NTSTATUS SeSdDefault(SD_MAPPING mapping, BOOLEAN container, SD_BLOB **out);
/* adds an allow entry for a sid unless the list already has one for it. */
NTSTATUS SeSdAppendAllowAce(const SD_BLOB *sd, const UCHAR *sid, ACCESS_MASK mask, UCHAR flags, SD_BLOB **out);
/* descriptors of the objects the kernel makes at boot, see sd.c. */
#define SE_BOOT_PLAIN 0
#define SE_BOOT_CREATABLE 1
#define SE_BOOT_INTERACTIVE 2
#define SE_BOOT_PLAIN_SYSTEM 3 /* the system and the administrators only. */
NTSTATUS SeSdBootDefault(SD_MAPPING mapping, BOOLEAN container, ULONG kind, SD_BLOB **out);
/* for an object nobody gave a descriptor: the system and the administrators own it. */
NTSTATUS SeSdSystemDefault(SD_MAPPING mapping, BOOLEAN container, SD_BLOB **out);
/* applies the parts named by information, with the kernel's checks for a user mode caller. */
NTSTATUS SeSdSet(ULONG information, const SD_BLOB *modification, const SD_BLOB *old, SD_MAPPING mapping,
                 KPROCESSOR_MODE mode, SD_BLOB **out);
/* the parts named by information in NtQuerySecurityObject's layout. *length is the room in, the size needed out. */
NTSTATUS SeSdQuery(ULONG information, const SD_BLOB *sd, PVOID buffer, PULONG length);
/* the rights a handle needs to read or change the parts named by information. */
ACCESS_MASK SeSdReadRights(ULONG information);
ACCESS_MASK SeSdWriteRights(ULONG information);

/* builds a descriptor from parts, for the kernel's defaults. the dacl entries are allow aces. */
typedef struct _SD_ACE {
    UCHAR Flags;
    ULONG Mask;
    const UCHAR *Sid;
} SD_ACE;
NTSTATUS SeSdBuild(const UCHAR *owner, const UCHAR *group, USHORT control, const SD_ACE *dacl, ULONG dacl_count,
                   SD_BLOB **out);
/* the well known sids, 12 to 28 bytes each. */
extern const UCHAR SeSidSystem[12], SeSidAdministrators[16], SeSidUsers[16], SeSidEveryone[12],
    SeSidAuthenticatedUsers[12], SeSidCreatorOwner[12], SeSidTrustedInstaller[32], SeSidAllAppPackages[16],
    SeSidRestrictedPackages[16];

/*
 * access checks against descriptors, se/access.c. the subject is the token the calling thread acts with,
 * or the primary one with SE_ACCESS_AS_SELF. kernel mode callers are not checked, they decide for themselves.
 */
#define SE_ACCESS_AS_SELF 0x1       /* the process's token, like OpenThreadToken with OpenAsSelf. */
#define SE_ACCESS_BACKUP_INTENT 0x2 /* a file or key opened for backup or restore, which those privileges open up. */
#define SE_LOAD_DRIVER_PRIVILEGE 10
#ifndef SE_BACKUP_PRIVILEGE
#define SE_BACKUP_PRIVILEGE 17
#define SE_RESTORE_PRIVILEGE 18
#define SE_DEBUG_PRIVILEGE 20
#endif
extern BOOLEAN SeAccessEnforced;
/*
 * fails with STATUS_ACCESS_DENIED, the status of a missing privilege, or STATUS_BAD_IMPERSONATION_LEVEL for
 * a thread that may only identify a client. desired may hold MAXIMUM_ALLOWED and generic rights. *granted
 * is what a handle gets, previous included. a NULL descriptor and the system's own token always pass.
 */
NTSTATUS SeCheckAccess(const SD_BLOB *sd, SD_MAPPING mapping, ACCESS_MASK desired, ACCESS_MASK previous, ULONG flags,
                       ACCESS_MASK *granted);
/* false when checks are turned off in the kernel, and for the system's own token. */
BOOLEAN SeAccessCheckRequired(void);
/* true for an enabled privilege of this luid, or the system token. */
BOOLEAN SeThreadHasPrivilege(ULONG luid);
/* whether the token may skip traverse checks on the directories leading to an object. */
BOOLEAN SeThreadBypassesTraverse(void);
/* the integrity level of the thread's token and of its process, as a rid. */
ULONG SeThreadIntegrityRid(void);
/* logs a refusal when the trace-access kernel option is set. */
void SeTraceDescriptor(const SD_BLOB *sd);
void SeTraceDenial(PCSTR what, const UNICODE_STRING *name, ACCESS_MASK desired, NTSTATUS status);
extern BOOLEAN SeTraceAccess;

/* descriptors of mimefs files, io/mimefs_sec.c. */
void MimeUserSid(UCHAR sid[28]);
NTSTATUS MimeFsRomSecurity(SD_BLOB **out);
NTSTATUS MimeFsEffectiveSecurity(ULONG volume, ULONG64 host, PCUNICODE_STRING path, ULONG up, BOOLEAN directory,
                                 SD_BLOB **out);
NTSTATUS MimeFsStoreSecurity(ULONG64 host, SD_BLOB *sd);
void MimeFsSecurityChanged(void);
#ifndef STATUS_MORE_PROCESSING_REQUIRED
#define STATUS_MORE_PROCESSING_REQUIRED ((NTSTATUS)0xC0000016L)
#endif
/* the stored descriptor facts the host reported when opening a file: MimeFsOpen's sd_ fields. */
typedef struct _MIMEFS_STORED {
    ULONG Status, Length, Distance;
    const UCHAR *Data;
} MIMEFS_STORED;
/* counts the stored descriptors written and the names moved, after which what was known of them is not. */
ULONG64 MimeFsSecurityEpoch(void);
NTSTATUS MimeFsCheckOpen(ULONG volume, ULONG64 host, PCUNICODE_STRING path, BOOLEAN directory, ACCESS_MASK desired,
                         ULONG options, ULONG disposition, BOOLEAN created, const MIMEFS_STORED *known, ACCESS_MASK *granted);
NTSTATUS MimeFsCheckRomOpen(ACCESS_MASK desired, ULONG options, ACCESS_MASK *granted);
NTSTATUS MimeFsCheckRight(ULONG volume, ULONG64 host, PCUNICODE_STRING path, BOOLEAN directory, ACCESS_MASK want);
ACCESS_MASK MimeFsMaximumAccess(ULONG volume, ULONG64 host, PCUNICODE_STRING path, BOOLEAN directory);
NTSTATUS MimeFsPinSecurity(ULONG volume, ULONG64 host, PCUNICODE_STRING path);
NTSTATUS MimeFsAssignNewFile(ULONG volume, ULONG64 host, PCUNICODE_STRING path, BOOLEAN directory, SD_BLOB *creator,
                             KPROCESSOR_MODE mode);

/* computed before the object exists, so a refusal creates nothing. */
NTSTATUS ObComputeSecurity(POBJECT_TYPE type, const OBJECT_ATTRIBUTES *attributes, PVOID parent, KPROCESSOR_MODE mode,
                           SD_BLOB **sd);
void ObAttachSecurity(PVOID object, SD_BLOB *sd);
/* from the creation attributes and the directory the object joins. */
NTSTATUS ObAssignSecurity(PVOID object, const OBJECT_ATTRIBUTES *attributes, PVOID parent, KPROCESSOR_MODE mode);
NTSTATUS ObAssignBootSecurity(PVOID object);
/* checks a user mode open of an existing object against its descriptor. *granted is what the handle gets. */
NTSTATUS ObCheckOpenAccess(PVOID object, ACCESS_MASK desired, KPROCESSOR_MODE mode, ACCESS_MASK *granted);
NTSTATUS ObCheckOpenAccessEx(PVOID object, ACCESS_MASK desired, KPROCESSOR_MODE mode, ULONG flags, ACCESS_MASK *granted);
NTSTATUS ObCheckCreateAccess(PVOID directory, KPROCESSOR_MODE mode);
/* the whole descriptor in its own blob, from the object or its file system. */
NTSTATUS ObReferenceSecurity(PVOID object, SD_BLOB **sd);
NTSTATUS ObStoreSecurity(PVOID object, SD_BLOB *sd);
NTSTATUS ObStoreDefaultSecurity(PVOID object, SD_BLOB *sd);
NTSTATUS ObCreateHandle(PEPROCESS process, PVOID object, ACCESS_MASK access, ULONG attributes, PHANDLE handle);
NTSTATUS ObpQueryNameString(PVOID object, PUNICODE_STRING name, PWSTR buffer, ULONG buffer_chars);
BOOLEAN ObpObjectCallbacksPresent(PVOID object);
struct OB_CALLS;
NTSTATUS ObpCallPreCallbacks(PVOID object, ACCESS_MASK *access, BOOLEAN duplicate, BOOLEAN kernel_handle,
                             PEPROCESS source, PEPROCESS target, struct OB_CALLS **out);
void ObpCallPostCallbacks(struct OB_CALLS *calls, PVOID object, ACCESS_MASK granted, NTSTATUS result,
                          BOOLEAN duplicate, BOOLEAN kernel_handle);
NTSTATUS ObInheritHandles(PEPROCESS parent, PEPROCESS child);
NTSTATUS ObInheritHandleList(PEPROCESS parent, PEPROCESS child, const HANDLE *list, ULONG count);
NTSTATUS ObCloseHandle(HANDLE handle, KPROCESSOR_MODE mode);
NTSTATUS ObLookupObjectName(PUNICODE_STRING name, HANDLE root, ULONG attributes, POBJECT_TYPE type,
                            KPROCESSOR_MODE mode, PVOID parse_context, PVOID *object);
NTSTATUS ObInsertIntoDirectory(POBJECT_DIRECTORY dir, PVOID object, PCUNICODE_STRING name);
BOOLEAN ObDirectoryHasName(POBJECT_DIRECTORY dir, PCUNICODE_STRING name);
NTSTATUS ObCreateDirectory(PCWSTR path, POBJECT_DIRECTORY *out);
NTSTATUS ObCreateSymbolicLink(PCWSTR link, PCWSTR target);
NTSTATUS ObInitializeHandleTable(PHANDLE_TABLE table);
void ObKillProcessHandles(PEPROCESS process);
NTSTATUS ObDuplicateHandle(PEPROCESS source_process, HANDLE source, PEPROCESS target_process, PHANDLE target,
                           ACCESS_MASK access, ULONG attributes, ULONG options);
PDISPATCHER_HEADER ObGetWaitObject(PVOID object);
/* the object of one of two types behind a handle of the calling process, or none. needs no kernel lock. */
PVOID ObReferenceHandleFast(HANDLE handle, ACCESS_MASK access, POBJECT_TYPE type, POBJECT_TYPE other);
extern BOOLEAN ObAuditHandleAccess;
/* lets go of a reference unless it is the last one, which takes the kernel lock to let go of. */
BOOLEAN ObDereferenceObjectFast(PVOID object);
NTSTATUS ObCreateSymbolicLinkObject(PCUNICODE_STRING link, PCUNICODE_STRING target, BOOLEAN permanent);
void ObMakeTemporaryObject(PVOID object);

/* ------------------------------------------------------------------ ps */

typedef struct _ETHREAD {
    KTHREAD Tcb;
    CLIENT_ID Cid;
    PVOID WorkerFactory; /* referenced until thread rundown */
    BOOLEAN WorkerReady, WorkerWaited, RegistryNotify;
    PVOID StartAddress;
    PVOID Win32StartAddress;
    PVOID TopLevelIrp;          /* IoSetTopLevelIrp's, for file systems and filters. */
    NTSTATUS ExitStatus;
    BOOLEAN SystemThread;
    BOOLEAN HasTerminated;
    BOOLEAN Initialized;
    BOOLEAN DeadThread;
    LIST_ENTRY ThreadListEntry; /* in EPROCESS. */
    PVOID UserStackAllocation;
    SIZE_T UserStackSize;
    ULONG_PTR UserStackGuard; /* the stack guard page, whose first touch is a stack overflow. */
    PVOID NativeStackAllocation; /* the translator's own stack in x86 and x64 processes. */
    /* until the thread first runs, where its start context goes and where LdrInitializeThunk then runs from. */
    ULONG_PTR FirstEntryContext;
    ULONG_PTR FirstEntryStack;
    SIZE_T NativeStackSize;
    ULONG64 CreateTime;
    ULONG64 ExitTime;
    LONG_PTR SameThreadApcFlags;
    struct _TOKEN *ImpersonationToken; /* referenced, NULL when the thread acts as its process. */
    UCHAR ImpersonationLevel;
    BOOLEAN CopyOnOpen;
    BOOLEAN EffectiveOnly;
    UCHAR CreateQos;            /* impersonation level the file being created asks for, plus one. 0 for none. */
    BOOLEAN CreateQosEffective;
    BOOLEAN DynamicCodeAllowed; /* ThreadDynamicCodePolicyInfo: this thread may opt out of a dynamic code ban. */
    PVOID ParseRootObject;      /* the handle object a name is looked up from. ParseRootAccess holds its rights. */
    ACCESS_MASK ParseRootAccess;
    BOOLEAN HideFromDebugger;
    NTSTATUS PendingException;  /* raised as the system call returns, for a failed strict handle check. */
    PVOID CreateEa;             /* the extended attributes of the file being created, a kernel copy. */
    ULONG CreateEaLength;
    UCHAR IoCountKind; /* pending service byte-accounting kind, plus one. */
    ULONG SubjectLockDepth;
    PKQUEUE KernelQueue;
    LIST_ENTRY KernelQueueLink;
    BOOLEAN KernelQueueActive, ResumeQueueSlot;
} ETHREAD;

MIME_STATIC_ASSERT(sizeof(ETHREAD) == 1184, "ethread size");
MIME_STATIC_ASSERT(offsetof(ETHREAD, Tcb) == 0, "ethread tcb");
MIME_STATIC_ASSERT(offsetof(ETHREAD, Cid) == 928, "ethread cid");
MIME_STATIC_ASSERT(offsetof(ETHREAD, WorkerReady) == 952, "ethread worker ready");
MIME_STATIC_ASSERT(offsetof(ETHREAD, WorkerWaited) == 953, "ethread worker waited");
MIME_STATIC_ASSERT(offsetof(ETHREAD, RegistryNotify) == 954, "ethread registry notify");
MIME_STATIC_ASSERT(offsetof(ETHREAD, StartAddress) == 960, "ethread start address");
MIME_STATIC_ASSERT(offsetof(ETHREAD, ResumeQueueSlot) == 1177, "ethread resume queue slot");

#define MIME_IMAGE_NAME_CHARS 260

/*
 * the dll the kernel maps into every process and enters user mode through: ntdll.dll for arm64 programs,
 * the xta64.dll translator for x86 and x64 ones. its exports are cached when loaded at boot.
 */
typedef struct _PSP_SYSTEM_DLL {
    PSECTION Section;
    PVOID Base;
    PVOID LdrInitializeThunk;
    PVOID RtlUserThreadStart;
    PVOID KiUserExceptionDispatcher;
    PVOID KiUserApcDispatcher;
    PVOID KiUserCallbackDispatcher;
} PSP_SYSTEM_DLL, *PPSP_SYSTEM_DLL;

typedef struct _EPROCESS {
    KPROCESS Pcb;
    HANDLE UniqueProcessId;
    HANDLE InheritedFromUniqueProcessId;
    ULONG64 SequenceNumber; /* how many processes were made before this one, plus one. */
    LIST_ENTRY ActiveProcessLinks;
    LIST_ENTRY ThreadListHead;
    volatile LONG ThreadCount;
    volatile LONG64 IoCounts[6]; /* read/write/other operations, followed by transferred bytes. */
    HANDLE_TABLE HandleTable;
    MMADDRESS_SPACE AddressSpace;
    /* the page ranges NtLockVirtualMemory locked, start and end pairs: MmLockedRanges of them. */
    ULONG_PTR *MmLockedRanges;
    ULONG MmLockedCount, MmLockedCapacity;
    PPEB Peb;
    PVOID SectionBaseAddress;
    PSECTION ImageSection;
    PVOID InstrumentationCallback; /* ProcessInstrumentationCallback, where returns to user mode go first. */
    PVOID NtdllBase;            /* base of the system dll. */
    PPSP_SYSTEM_DLL SystemDll;
    USHORT Machine;             /* of the program image. */
    USHORT Subsystem;           /* of the program image, kept after the image section is let go at exit. */
    PVOID Wow64Peb;             /* the 32-bit peb of a wow64 process. */
    CHAR ImageFileName[16];
    WCHAR ImagePathBuffer[MIME_IMAGE_NAME_CHARS];
    UNICODE_STRING ImagePath;
    NTSTATUS ExitStatus;
    BOOLEAN Terminating;
    BOOLEAN Exited;
    /* the exit status is known once the last thread ends, before the handles close. */
    BOOLEAN ExitStatusReady;
    BOOLEAN SystemProcess;
    BOOLEAN ParametersInitialized;
    PVOID Win32Process;
    PVOID KernelCallbackTable;
    ULONG64 MimeRequestId; /* the host run request that created the process. */
    ULONG64 MimeDebugRequest; /* the one whose terminal gets its debug output: its own, or that of its ancestors. */
    BOOLEAN MimeUserProgram; /* a run started it or its ancestors, counted in MimeSharedPage.user_processes. */
    struct _MIME_CONSOLE *Console; /* the attached console, io/console.c. */
    PVOID ConsoleCtrlRoutine;      /* kernelbase's, started on a new thread for each ctrl event. */
    ULONG ConsoleGroup;            /* process group of GenerateConsoleCtrlEvent. */
    struct _MIME_CONSOLE *ConsoleHint; /* the terminal of the run the process descends from, which AllocConsole may take. */
    ULONG TimerResolution; /* what NtSetTimerResolution asked for, 0 when nothing, ex/sysinfo.c. */
    UCHAR PriorityClass;   /* PROCESS_PRIORITY_CLASS_*, ps/priority.c. */
    BOOLEAN Foreground;
    BOOLEAN DisableBoost;
    ULONG DefaultHardErrorMode; /* SetErrorMode, with the bits a job forces. */
    /* dbgk/debug.c: the debug object that debugs it, referenced, whether its children escape it, whether its creation
     * was told. */
    PVOID DebugPort;
    BOOLEAN NoDebugInherit;     /* ProcessDebugFlags inverted: 0 inherits debuggers (default). */
    BOOLEAN DebugCreateReported;
    ULONG64 CreateTime;
    ULONG64 ExitTime;
    ULONG64 GoneKernelTime;
    ULONG64 GoneUserTime;
    KEVENT ExitEvent;
    struct EJOB *Job; /* ps/job.c. */
    LIST_ENTRY JobLinks;
    struct _TOKEN *Token; /* the primary token, referenced. */
    BOOLEAN TokenFrozen;  /* the first thread has run, so the token can no longer change. */
    /* ps/mitigation.c. */
    ULONG64 MitigationMap[3];                     /* the creation options, in the kernel's layout. */
    ULONG64 MitigationFlags[2];                   /* the same as PROCESS_CREATION_MITIGATION_POLICY and POLICY2. */
    ULONG MitigationPolicy[MIME_POLICY_COUNT];    /* the flag word of each PROCESS_MITIGATION_POLICY class. */
    ULONG ChildProcessPolicy;                     /* PROCESS_CREATION_CHILD_PROCESS_*. */
    ULONG Win32kFilter[2];
    ULONG AllApplicationPackagesPolicy, DesktopAppPolicy, ComponentFilter;
    /* ps/shutdown.c. */
    ULONG ShutdownLevel; /* SetProcessShutdownParameters, 0x280 until it is called. */
    ULONG ShutdownFlags; /* SHUTDOWN_NORETRY. */
    LONG ShutdownState;  /* PS_SHUTDOWN_* of the shutdown in progress. */
    BOOLEAN ServiceController; /* services.exe, which shutdown gives the services' time. */
    ULONG SessionId;           /* from the creation token, 0 for the services and the system. */
    EX_RUNDOWN_REF ExitRundown;
} EPROCESS;

extern LIST_ENTRY PsActiveProcessHead;
void ExReleaseTimerResolution(PEPROCESS process);
NTSTATUS ExpSetProcessTimerResolution(ULONG desired, BOOLEAN set, PULONG current);
/* ps/job.c: what a process's jobs impose on it. */
ULONG PspJobForcedErrorMode(PEPROCESS process);
PVOID *PspJobAtomTableSlot(PEPROCESS process);
BOOLEAN PspJobChargeCommit(PEPROCESS process, SIZE_T held_pages, SIZE_T pages);
void PspJobReturnCommit(PEPROCESS process, SIZE_T pages);
void ExpFreeAtomTable(PVOID table);
extern PEPROCESS PsIdleProcess;
extern POBJECT_TYPE PsProcessTypeObject;
extern POBJECT_TYPE PsThreadTypeObject;

/* like Windows, a 32-bit program on x64 runs natively on the 64-bit ntdll and wow64.dll. arm64 translates it. */
FORCEINLINE BOOLEAN PspIsWow64Process(PEPROCESS process)
{
    return MIME_NATIVE_MACHINE == IMAGE_FILE_MACHINE_AMD64 && process->Machine == IMAGE_FILE_MACHINE_I386;
}

FORCEINLINE PEPROCESS PsCurrentProcess(void)
{
    return (PEPROCESS)KiCurrentThread()->Process;
}

FORCEINLINE PETHREAD PsCurrentThread(void)
{
    return (PETHREAD)KiCurrentThread();
}

void PsInitialize(void);
void PsInitializeIdleThread(void);
PVOID PsCreateIdleThread(PKPRCB prcb);
NTSTATUS PspCreateThread(PEPROCESS process, BOOLEAN system, PKSTART_ROUTINE routine, PVOID context,
                         PETHREAD *out);
NTSTATUS PspCreateUserThread(PEPROCESS process, PVOID start, PVOID parameter, ULONG flags,
                             SIZE_T stack_reserve, SIZE_T stack_commit, PETHREAD *out);
typedef struct _MIME_CONSOLE MIME_CONSOLE;
NTSTATUS PsCreateUserProcess(PCUNICODE_STRING image_dos_path, PCUNICODE_STRING command_line,
                             PCUNICODE_STRING current_directory, ULONG64 request_id, MIME_CONSOLE *console,
                             BOOLEAN elevated, PEPROCESS *out);
/* the service control manager, a system process the host never asked for. */
NTSTATUS PsStartServiceController(void);
DECLSPEC_NORETURN void PspExitThread(NTSTATUS status);
NTSTATUS PspNotifyProcessCreate(PEPROCESS process, PCUNICODE_STRING image, PCUNICODE_STRING command_line);
void PspNotifyProcess(PEPROCESS process, BOOLEAN create);
void PspNotifyThread(PETHREAD thread, BOOLEAN create);
void PspNotifyImage(PCUNICODE_STRING name, PEPROCESS process, PVOID base, SIZE_T size, PFILE_OBJECT file);
BOOLEAN PspImageNotifyRegistered(void);
NTSTATUS PspSuspendResumeProcess(PEPROCESS process, BOOLEAN suspend);
NTSTATUS PspTerminateProcess(PEPROCESS process, NTSTATUS status);
/* ps/mitigation.c. */
NTSTATUS PspResolveMitigationOptions(PEPROCESS parent, const ULONG64 requested[3], ULONG64 effective[3]);
void PspApplyMitigationOptions(PEPROCESS process, const ULONG64 effective[3]);
void PspApplyChildProcessPolicy(PEPROCESS process, ULONG policy);
NTSTATUS PspSetMitigationPolicy(HANDLE handle, PVOID info, ULONG length);
NTSTATUS PspQueryMitigationPolicy(PEPROCESS process, PVOID info, ULONG length, PULONG returned);
NTSTATUS PspSetThreadDynamicCodePolicy(PETHREAD thread, PVOID info, ULONG length);
BOOLEAN PsDynamicCodeBlocked(PEPROCESS target);
#define PROCESS_CREATE_FLAGS_BREAKAWAY 0x00000001
void PspInitializeJobs(void);
NTSTATUS PspInheritJob(PEPROCESS process, PEPROCESS parent, ULONG flags);
NTSTATUS PspReferenceJobForCreation(const HANDLE *list, ULONG count, struct EJOB **job);
NTSTATUS PspAssignNewProcessToJob(struct EJOB *job, PEPROCESS process);
void PspJobProcessExit(PEPROCESS process);
void PsDumpThreads(void);
void KiTimelineNote(ULONG kind, const char *text, ULONG64 detail);
extern BOOLEAN KiTimelineOn;
void NpfsDumpState(void);
PVOID KiSatisfiedWaitObject(PKTHREAD thread);
void KiDumpServiceCalls(void);
void ExInitializeAlpc(void);
void ExAlpcProcessExit(PEPROCESS process);
void ExInitializeWorkerFactory(void);
void ExWorkerFactoryThreadExit(PETHREAD thread);
PVOID ExWorkerFactoryPacketQueued(PVOID factory);
void ExWorkerFactoryCheck(PVOID factory);
NTSTATUS IopRemoveCompletionPackets(PVOID port, PVOID out, ULONG count, PULONG removed, PLARGE_INTEGER timeout);
LONG IopCompletionDepth(PVOID port);
void IopBindCompletionFactory(PVOID port, PVOID factory, BOOLEAN bind);
extern POBJECT_TYPE IoCompletionObjectType;
PEPROCESS PspLookupProcess(HANDLE pid);
PETHREAD PspLookupThread(HANDLE tid);
NTSTATUS IopQueueCompletion(PVOID port, PVOID key, PVOID apc_context, NTSTATUS status, ULONG_PTR information);
BOOLEAN IopRemoveCompletionPacket(PVOID port, ULONG64 values[4]);
NTSTATUS PspAllocateId(PVOID object, PHANDLE id);
void PspFreeId(HANDLE id);
NTSTATUS PsReferenceProcessHandle(HANDLE handle, ACCESS_MASK access, PEPROCESS *process);
NTSTATUS PsReferenceThreadHandle(HANDLE handle, ACCESS_MASK access, PETHREAD *thread);
void PspReapDeadThreads(void);
void PspStartReaper(void);
extern PSP_SYSTEM_DLL PspNativeSystemDll;
extern PSP_SYSTEM_DLL PspX86SystemDll;
NTSTATUS PspInitializeSystemDll(void);
PPSP_SYSTEM_DLL PspSystemDllForMachine(USHORT machine);
extern PSECTION PspWow64NtdllSection;
ULONG PspWow64NtdllExport(const char *name);
extern PSECTION PspX64NtdllSection;

/* ------------------------------------------------------------------ se */

/* se/token.c: a process's primary token and a thread's identity. */
void SepInitialize(void);
NTSTATUS SepAssignProcessToken(PEPROCESS child, PEPROCESS parent);
NTSTATUS SepSetProcessToken(PEPROCESS process, struct _TOKEN *token);
struct _TOKEN *SepCreateServiceControllerToken(void);
struct _TOKEN *SepCreateElevatedUserToken(void);
NTSTATUS SepAssignNewProcessSecurity(PEPROCESS process, PETHREAD thread, SD_BLOB *process_offer, SD_BLOB *thread_offer,
                                     KPROCESSOR_MODE mode);
ULONG SepTokenSessionId(PEPROCESS process);
void SepFreeProcessToken(PEPROCESS process);
void SepFreeThreadToken(PETHREAD thread);
struct _TOKEN *SepReferenceEffectiveToken(PETHREAD thread);
NTSTATUS SepImpersonateClient(PETHREAD thread, struct _TOKEN *token, BOOLEAN copy_on_open, BOOLEAN effective_only,
                              ULONG level);
NTSTATUS SepSetThreadToken(HANDLE thread_handle, PVOID info, ULONG length);
NTSTATUS SepSetProcessAccessToken(HANDLE process_handle, PVOID info, ULONG length);
NTSTATUS SepReferenceTokenForNewProcess(HANDLE handle, struct _TOKEN **out);
struct _TOKEN *SepDuplicateForPipe(struct _TOKEN *token, ULONG level, BOOLEAN effective_only);

/* ------------------------------------------------------------------ io */

extern POBJECT_TYPE IoDeviceObjectType;
extern POBJECT_TYPE IoDriverObjectType;
extern POBJECT_TYPE IoFileObjectTypeObject;

void IoInitialize(void);
void IoCreateMmcssDevice(void);
NTSTATUS IoCreateDriver(PCWSTR name, PDRIVER_INITIALIZE init, PDRIVER_OBJECT *out);
NTSTATUS IopCreateFile(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK iosb,
                       ULONG file_attributes, ULONG share, ULONG disposition, ULONG options, KPROCESSOR_MODE mode);
NTSTATUS IopCreateFileEx(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK iosb,
                         ULONG file_attributes, ULONG share, ULONG disposition, ULONG options, KPROCESSOR_MODE mode,
                         BOOLEAN stat_only);
NTSTATUS IopCreateFileChecked(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK iosb,
                              ULONG share, ULONG disposition, ULONG options);
NTSTATUS IopOpenFileObject(PCUNICODE_STRING path, ACCESS_MASK access, ULONG options, PFILE_OBJECT *out);
NTSTATUS IopSynchronousRequest(PFILE_OBJECT file, UCHAR major, UCHAR minor, PVOID buffer, ULONG length,
                               PIO_STACK_LOCATION params, PIO_STATUS_BLOCK iosb);
NTSTATUS IoRenameFileObject(PFILE_OBJECT file, PCWSTR new_name, BOOLEAN replace);
const MimeRomEntry *IoGetRomFile(PFILE_OBJECT file);
BOOLEAN IoGetFileWindow(PFILE_OBJECT file, PULONG64 pa, PULONG64 size, PVOID *ref);
/* the same for an image section, whose file then cannot be deleted. */
BOOLEAN IoGetImageFileWindow(PFILE_OBJECT file, BOOLEAN warm, PULONG64 pa, PULONG64 size, PVOID *ref);
/*
 * for a data file section: a window that is the file's own pages both ways. writable asks for one the guest
 * may write, which first extends the file to minimum_size, as Windows does for a section.
 */
BOOLEAN IoGetFileWindowEx(PFILE_OBJECT file, BOOLEAN writable, ULONG64 minimum_size, PULONG64 pa, PULONG64 size, PVOID *ref);
void IoReleaseFileWindow(PVOID ref);

NTSTATUS PspBuildEnvironment(USHORT machine, PWCHAR *block, SIZE_T *bytes);
NTSTATUS PspAdaptEnvironment(USHORT machine, const WCHAR *in, SIZE_T in_bytes, PWCHAR *block, SIZE_T *bytes);

/* cm, the configuration manager. */
extern POBJECT_TYPE CmKeyType;
extern volatile ULONG64 CmpWriteGeneration;
ULONG CmQueryKeyObjectName(PVOID key, PWCHAR out, ULONG capacity);
void CmInitSystem1(void);
/* answers the thread's pending registry notifications with the clean up status. */
void CmNotifyRunDown(PETHREAD thread);
/* makes the registry journal durable before power off. */
NTSTATUS CmpJournalShutdown(void);
NTSTATUS CmQueryValue(PCWSTR key_path, PCWSTR name, PULONG type, PVOID data, PULONG length);
NTSTATUS CmQueryValueUnlessBusy(PCWSTR key_path, PCWSTR name, PULONG type, PVOID data, PULONG length);
NTSTATUS CmSetValue(PCWSTR key_path, PCWSTR name, ULONG type, const void *data, ULONG length);
NTSTATUS CmDeleteValue(PCWSTR key_path, PCWSTR name);
NTSTATUS CmDeleteKey(PCWSTR key_path);
NTSTATUS CmEnumerateValues(PCWSTR key_path,
                           void (*fn)(PVOID ctx, PCWSTR name, ULONG name_chars, ULONG type, const void *data, ULONG length),
                           PVOID ctx);

/* io/fscache.c: the file data cache of the host backed volumes. */
typedef struct _MIMEFS_CACHE MIMEFS_CACHE;
void FsCacheInitialize(void);
ULONG FsCacheAge(ULONG64 now_100ns); /* closes the windows of big files idle for a while, returns how many. */
BOOLEAN FsCacheHasBigIdle(void);
ULONG FsCacheTrim(ULONG keep); /* closes the idle file windows down to keep entries, returns how many. */
MIMEFS_CACHE *FsCacheOpen(ULONG volume, const MimeFsInfo *info);
void FsCacheClose(MIMEFS_CACHE *cache);
void FsCacheInvalidate(ULONG volume, ULONG64 file_id);
BOOLEAN FsCacheRead(MIMEFS_CACHE *cache, ULONG64 host_handle, ULONG64 offset, PUCHAR out, ULONG length, PULONG done);
BOOLEAN FsCacheGetWindow(MIMEFS_CACHE *cache, ULONG64 host_handle, BOOLEAN warm, PULONG64 pa, PULONG64 size);
/* a private, unshared window of a host handle. unmap it with FsCacheUnmapPrivate. */
BOOLEAN FsCacheMapPrivate(ULONG64 host_handle, BOOLEAN writable, PULONG64 pa);
void FsCacheUnmapPrivate(ULONG64 pa);
/* mm/virtual.c: copies through the target's present pages and returns how much it copied. */
SIZE_T MmCopyToProcessFast(PEPROCESS process, PVOID dst, const void *src, SIZE_T length);
/* the process may be the current one or another, from any thread. */
NTSTATUS IopCopyToProcess(PEPROCESS process, PVOID dst, const void *src, SIZE_T length);

/* io/fswrite.c: small writes to a host backed file, buffered in the guest and sent to the host together. */
typedef struct _FS_WB {
    LIST_ENTRY Links;    /* on the kept buffers list while this one holds one. */
    PUCHAR Buffer;
    ULONG64 Start;       /* the file offset of Buffer[0]. */
    ULONG Length;        /* buffered bytes the host does not have yet. */
    ULONG Idle;          /* flusher ticks that found it clean. */
    ULONG Volume;
    ULONG64 FileId;
    ULONG64 Host;        /* the host handle flushes write to. */
    PCUNICODE_STRING Name;
    NTSTATUS Failed;     /* last writeback status; a successful retry clears it. */
    UNICODE_STRING ClosedName; /* moved from the final file object on failed close. */
    PVOID ClosedOwner;   /* closed FCB retained with its host handle until writeback completes. */
    BOOLEAN Kept;
} FS_WB;
NTSTATUS MimeFsHostStatus(ULONG64 host_status, BOOLEAN path_missing);
void FsWbInitialize(void);
void FsWbOpen(FS_WB *wb, ULONG volume, ULONG64 file_id, ULONG64 host, PCUNICODE_STRING name);
/* FALSE when the write must go straight to the host. */
BOOLEAN FsWbWrite(FS_WB *wb, ULONG64 offset, const void *data, ULONG length, NTSTATUS *status);
/* flushes this handle's buffer and those of the file's other handles. */
NTSTATUS FsWbSync(FS_WB *wb);
NTSTATUS FsWbFlushRange(ULONG volume, ULONG64 file_id, ULONG64 offset, ULONG64 length, PULONG_PTR written);
NTSTATUS FsWbSetSize(FS_WB *wb, ULONG64 size, BOOLEAN allocation);
/* the end of what this handle buffered and the host has not got yet, 0 when nothing. */
ULONG64 FsWbPendingEnd(FS_WB *wb);
/* flushes only the file's other handles. */
NTSTATUS FsWbSyncOthers(FS_WB *wb);
/* flushes buffers for the file of this name, or for every file below it when it is a directory. */
NTSTATUS FsWbSyncPath(ULONG volume, PCUNICODE_STRING path, BOOLEAN directory);
/* held while a file object's name is replaced, since matching by name reads it. */
void FsWbNameLock(void);
void FsWbNameUnlock(void);
/* flushes the handle's buffer and releases it. */
void FsWbClose(FS_WB *wb);
BOOLEAN FsWbFinishClose(FS_WB *wb, PVOID owner, PUNICODE_STRING closing_name);
/* flushes everything, for shutdown. */
NTSTATUS FsWbFlushAll(void);
NTSTATUS FsWbZeroRange(FS_WB *wb, ULONG64 op, ULONG64 start, ULONG64 end, PULONG64 zeroed);
NTSTATUS MmZeroMappedFile(FS_WB *wb, ULONG64 op, ULONG64 start, ULONG64 end);
NTSTATUS MmWriteMappedFile(FS_WB *wb, ULONG64 offset, const void *data, ULONG length, PULONG64 written);
NTSTATUS FsWbFlushVolume(ULONG volume);
/* a file with a section or window in use buffers no writes, see io/fswrite.c. */
BOOLEAN FsWbPinMapping(ULONG volume, ULONG64 file_id, BOOLEAN image);
void FsWbUnpinMapping(ULONG volume, ULONG64 file_id, BOOLEAN image);
BOOLEAN FsWbIsMapped(ULONG volume, ULONG64 file_id);
/* a file whose image section is in use cannot be deleted, as in windows. */
BOOLEAN FsWbIsImageMapped(ULONG volume, ULONG64 file_id);
BOOLEAN FsWbAnyMapped(void);
NTSTATUS IoReadFileObject(PFILE_OBJECT file, PVOID buffer, ULONG length, ULONG64 offset, PULONG read);
NTSTATUS IoWriteFileObject(PFILE_OBJECT file, const void *buffer, ULONG length, ULONG64 offset, PULONG written);
void IopInitializeCompletion(void);
void IopInitializeWaitPackets(void);
void IopInitializeNull(void);
void IopInitializeBluetooth(void);
void IopInitializeTpm(void);
BOOLEAN CmBootAccepted(void);
ULONG64 IopBeginBootDriverAttempt(PCUNICODE_STRING name);
void IopEndBootDriverAttempt(ULONG64 attempt, NTSTATUS status);
void KiInitializeTransactions(void);
void NTAPI TmShutdownSystem(void);
void IopInitializeCodec(void);
void IopInitializeNamedPipes(void);
void IopQueueCompletionApc(PETHREAD thread, PVOID routine, PVOID context, PIO_STATUS_BLOCK iosb);
/* wow64 flags a 32-bit status block with bit 0 of the apc routine. internally bit 0 of the block's address carries it. */
void IopTakeIosb32(PVOID *apc_routine, PIO_STATUS_BLOCK *iosb);
ULONG IopIosbImage(PIO_STATUS_BLOCK iosb, NTSTATUS status, ULONG_PTR information, PVOID *address, ULONG64 image[2]);
BOOLEAN IopIsNamedPipe(PFILE_OBJECT file);
NTSTATUS NpfsReadWrite(PFILE_OBJECT file, BOOLEAN write, HANDLE event, PVOID apc_routine, PVOID apc_context,
                       PIO_STATUS_BLOCK iosb, PVOID buffer, ULONG length);
NTSTATUS NpfsFsControl(PFILE_OBJECT file, HANDLE event, PVOID apc_routine, PVOID apc_context, PIO_STATUS_BLOCK iosb,
                       ULONG code, PVOID input, ULONG in_len, PVOID output, ULONG out_len);
NTSTATUS NpfsCancel(PFILE_OBJECT file, PEPROCESS process, BOOLEAN one, PVOID apc_context);
/* a socket the host raised that neither the socket driver nor http.sys knows: true when a pipe to discord has it. */
BOOLEAN NpfsHostEvent(ULONG sock);
void IopInitializeAfd(void);
void IopInitializeRedirector(void);
void AfdInterrupt(void);
BOOLEAN IopIsAfd(PFILE_OBJECT file);
NTSTATUS AfdDeviceControl(PFILE_OBJECT file, HANDLE event, PVOID apc, PVOID context, PIO_STATUS_BLOCK iosb,
                          ULONG code, PVOID input, ULONG in_len, PVOID output, ULONG out_len);
NTSTATUS AfdReadWrite(PFILE_OBJECT file, BOOLEAN write, HANDLE event, PVOID apc, PVOID context, PIO_STATUS_BLOCK iosb,
                      PVOID buffer, ULONG length);
NTSTATUS AfdCancel(PFILE_OBJECT file, PETHREAD thread, PVOID iosb);

/* request.c: a user mode request a driver answers itself, maybe later. */
typedef struct IO_USER_REQUEST {
    LIST_ENTRY Links;  /* for the driver's queues. */
    PFILE_OBJECT File;
    PEPROCESS Process;
    PETHREAD Thread;
    PKEVENT Event;
    PVOID ApcRoutine, ApcContext;
    PIO_STATUS_BLOCK Iosb;
    PVOID Buffer;      /* the caller's. */
    ULONG Length;
    BOOLEAN Waiter;    /* a synchronous caller sleeps on Done and frees the request. */
    BOOLEAN Immediate; /* completed before its call returned. */
    UCHAR CountKind;
    KEVENT Done;
    NTSTATUS Status;
    ULONG_PTR Information;
} IO_USER_REQUEST;

#define IO_COUNT_READ 0
#define IO_COUNT_WRITE 1
#define IO_COUNT_OTHER 2
void IopCountOperation(ULONG kind, BOOLEAN bytes);
void IopCountProcessOperation(PEPROCESS process, ULONG kind);
void IopCountBytes(PEPROCESS process, UCHAR kind, NTSTATUS status, ULONG_PTR information);
UCHAR IopTakeCountKind(void);
void IopCountDone(void);
IO_USER_REQUEST *IopNewUserRequest(PFILE_OBJECT file, HANDLE event, PVOID apc_routine, PVOID apc_context,
                                   PIO_STATUS_BLOCK iosb, PVOID buffer, ULONG length, NTSTATUS *status);
NTSTATUS IopCopyToRequester(IO_USER_REQUEST *r, PVOID dst, const void *src, SIZE_T length);
void IopCompleteUserRequest(IO_USER_REQUEST *r, NTSTATUS status, ULONG_PTR information);
NTSTATUS IopImmediateUserRequest(IO_USER_REQUEST *r, NTSTATUS status, ULONG_PTR information);
NTSTATUS IopPendUserRequest(IO_USER_REQUEST *r);
void FsLocksInitialize(void);
void FsLocksCleanup(PFILE_OBJECT file, PEPROCESS process);
NTSTATUS FsLocksCancel(PFILE_OBJECT file, PETHREAD thread, PVOID iosb);
typedef struct FS_IO_RANGE {
    struct FS_IO_RANGE *Next;
    PFILE_OBJECT File;
    PEPROCESS Process;
    ULONG Volume;
    ULONG64 FileId, Start, Length;
    ULONG Key;
    BOOLEAN Write, Append, Held;
} FS_IO_RANGE;
NTSTATUS FsLocksBeginIo(FS_IO_RANGE *range, PFILE_OBJECT file, PEPROCESS process, BOOLEAN write,
                         ULONG64 start, ULONG64 length, ULONG key, BOOLEAN append);
void FsLocksEndIo(FS_IO_RANGE *range);
NTSTATUS FsLocksCancelThread(PETHREAD thread, PVOID iosb, BOOLEAN synchronous);
BOOLEAN MimeFsLockIdentity(PFILE_OBJECT file, PULONG volume, PULONG64 file_id);
BOOLEAN MimeFsQueryRomBasic(PFILE_OBJECT file, PFILE_BASIC_INFORMATION basic);
BOOLEAN MimeFsReadGenuineIntoBounce(PFILE_OBJECT file, ULONG64 offset, PUCHAR buffer, ULONG length,
                                    PIO_STATUS_BLOCK io);

/* fsnotify.c: file changes reported to watched directories. */
#define FILE_NOTIFY_CHANGE_FILE_NAME 0x00000001
#define FILE_NOTIFY_CHANGE_DIR_NAME 0x00000002
#define FILE_NOTIFY_CHANGE_ATTRIBUTES 0x00000004
#define FILE_NOTIFY_CHANGE_SIZE 0x00000008
#define FILE_NOTIFY_CHANGE_LAST_WRITE 0x00000010
#define FILE_NOTIFY_CHANGE_LAST_ACCESS 0x00000020
#define FILE_NOTIFY_CHANGE_CREATION 0x00000040
#define FILE_NOTIFY_CHANGE_SECURITY 0x00000100
#define FILE_NOTIFY_VALID_MASK 0x00000FFF
#define FILE_ACTION_ADDED 0x00000001
#define FILE_ACTION_REMOVED 0x00000002
#define FILE_ACTION_MODIFIED 0x00000003
#define FILE_ACTION_RENAMED_OLD_NAME 0x00000004
#define FILE_ACTION_RENAMED_NEW_NAME 0x00000005
void FsNotifyInitialize(void);
/* io/fsattr.c: a short-lived cache of name attributes. */
void FsAttrInitialize(void);
void FsAttrChanged(ULONG volume, const WCHAR *name, ULONG chars, BOOLEAN tree);
BOOLEAN FsAttrBegin(ULONG volume, PCUNICODE_STRING name, BOOLEAN promote, PLONG token);
BOOLEAN FsAttrLookup(ULONG volume, PCUNICODE_STRING name, PBOOLEAN missing, PBOOLEAN path_missing,
                     MimeFsInfo *info, MIMEFS_STORED *stored,
                     PUCHAR data);
#define ATTR_KEEP_NOTHING 0
#define ATTR_KEEP_FILE 1
#define ATTR_KEEP_MISSING 2
void FsAttrKeep(ULONG volume, PCUNICODE_STRING name, ULONG kind, const MimeFsInfo *info, LONG token,
                const MIMEFS_STORED *stored, ULONG64 epoch);
void FsAttrHostChange(ULONG id, ULONG action, const WCHAR *name, ULONG chars, BOOLEAN overflow);
BOOLEAN FsAttrIsHostWatch(ULONG id);
BOOLEAN FsAttrWatched(ULONG volume, PCUNICODE_STRING name, PLONG token);
BOOLEAN FsAttrUnchanged(ULONG volume, PCUNICODE_STRING name, LONG token);
/* fsnotify.c: starts the thread that fetches changes made by host programs. */
void FsNotifyHostStart(void);
void FsNotifyReport(ULONG volume, PCUNICODE_STRING path, ULONG action, ULONG filter);
void FsNotifyRename(ULONG volume, PCUNICODE_STRING from, PCUNICODE_STRING to, BOOLEAN directory);
void FsNotifyCleanup(PFILE_OBJECT file);
/* the host has file changes in watched directories to fetch. */
void FsNotifyHostInterrupt(void);
NTSTATUS FsNotifyCancel(PFILE_OBJECT file, PETHREAD thread, PVOID iosb);
/* mimefs.c: whether a file object is on a host backed volume, and the volume of an open directory. */
BOOLEAN IopIsMimeFs(PFILE_OBJECT file);
BOOLEAN IopIsLoadedDriverDevice(PFILE_OBJECT file);
NTSTATUS IopDriverReadWrite(PFILE_OBJECT file, BOOLEAN write, PVOID buffer, ULONG length, LONGLONG offset, ULONG key,
                            KPROCESSOR_MODE mode, PIO_STATUS_BLOCK user_iosb, PIO_STATUS_BLOCK iosb);
PIRP IopAllocateWaitIrp(PDEVICE_OBJECT device);
void IopSetFinalCompletion(PIO_STACK_LOCATION owner, PIO_COMPLETION_ROUTINE completion, PVOID context);
NTSTATUS IopCallAndWait(PDEVICE_OBJECT device, PIRP irp, PIO_STATUS_BLOCK user_iosb);
NTSTATUS IopCancelWaitRequests(PETHREAD thread, PVOID iosb);
NTSTATUS IopSubmitUserControl(PFILE_OBJECT file, UCHAR major, HANDLE event, PVOID apc, PVOID context,
                              PIO_STATUS_BLOCK iosb, ULONG code, PVOID input, ULONG in_len, PVOID output, ULONG out_len);
PIRP IopAllocateRequestIrp(CCHAR stack_size);
NTSTATUS IopCancelUserControls(PFILE_OBJECT file, PEPROCESS process, PETHREAD thread, PVOID iosb,
                               BOOLEAN synchronous, BOOLEAN drain);
NTSTATUS IopDriverControl(PFILE_OBJECT file, UCHAR major, ULONG code, PVOID input, ULONG in_len, PVOID output,
                          ULONG out_len, KPROCESSOR_MODE mode, PIO_STATUS_BLOCK iosb);
NTSTATUS MimeFsDirectoryVolume(PFILE_OBJECT file, PULONG volume, PULONG64 host_handle);
/* \Device\HarddiskVolumeN of a host volume, its length in characters. */
ULONG MimeFsVolumeDeviceName(ULONG host_volume, PWCHAR out, ULONG capacity);
/* makes or updates the volume of a host drive in *device, the volume answers no open while gone. */
NTSTATUS MimeFsDriveVolume(const MimeFsDrive *drive, BOOLEAN gone, PDEVICE_OBJECT *device);
/* fsdrives.c: the letters of the host's drives, made at boot and followed while the machine runs. */
void IopInitializeDrives(void);
void IopStartDrives(void);
void IopStartPnpHostChanges(void);
/* makes the tree hold an endpoint for each audio device the host has now. */
void IopSyncAudioEndpoints(void);
void IopPnpHostChanged(void);

/* a function of the pci bus as pci.sys reports it, with what the inbox inf of its class installs. */
typedef struct IOP_PCI_DEVICE {
    UCHAR Bus, Devfn, Header, Secondary;
    UCHAR Class, Subclass, Interface, Revision;
    UCHAR PortType; /* the pcie device or port type, 0xFF on conventional pci. */
    BOOLEAN HasSerial;
    USHORT Vendor, Device;
    ULONG Subsystem; /* windows' SUBSYS_, the subsystem in the high half and its vendor in the low one. */
    LONG Parent;     /* the bridge above it, -1 on the root bus. */
    ULONG Level;     /* of its device node, the root complex being 3. */
    ULONG64 Serial;
    WCHAR Instance[128];
    WCHAR HardwareIds[320];
    WCHAR CompatibleIds[320];
    PCWSTR Desc, ClassName, ClassGuid, Manufacturer, Service; /* only Desc when no inf installs it. */
} IOP_PCI_DEVICE;

/* pcibus.c: the functions of the pci bus in the order pci.sys enumerates them, scanned once; none on arm64. */
ULONG IopPciDevices(const IOP_PCI_DEVICE **devices);
/* the prefix of the instances a device's children get from plug and play, "4&3740937b&0" for a level 4 parent. */
void IopParentIdPrefix(PCWSTR parent, ULONG level, PWCHAR out, ULONG chars);
void IopDrivesInterrupt(void);

/* http.c: the http server driver. */
void IopInitializeHttp(void);
BOOLEAN IopIsHttp(PFILE_OBJECT file);
NTSTATUS HttpDeviceControl(PFILE_OBJECT file, HANDLE event, PVOID apc, PVOID context, PIO_STATUS_BLOCK iosb, ULONG code,
                           PVOID input, ULONG in_len, PVOID output, ULONG out_len);
NTSTATUS HttpCancel(PFILE_OBJECT file, PETHREAD thread, PVOID iosb);
/* a socket the host raised that the socket driver does not know: true when this driver watches it. */
BOOLEAN HttpHostEvent(ULONG sock);

/* hid.c: game controller hid and xusb devices. */
BOOLEAN IopIsPad(PFILE_OBJECT file);
NTSTATUS PadReadWrite(PFILE_OBJECT file, BOOLEAN write, HANDLE event, PVOID apc, PVOID context, PIO_STATUS_BLOCK iosb,
                      PVOID buffer, ULONG length);
NTSTATUS PadDeviceControl(PFILE_OBJECT file, HANDLE event, PVOID apc, PVOID context, PIO_STATUS_BLOCK iosb, ULONG code,
                          PVOID input, ULONG in_len, PVOID output, ULONG out_len);
NTSTATUS PadCancel(PFILE_OBJECT file, PETHREAD thread, PVOID iosb);

/* hidparse.c: a report descriptor's top level collections with their preparsed data, and its report ids. */
typedef struct HIDP_COLLECTION {
    USHORT UsagePage, Usage;
    USHORT InputLength, OutputLength, FeatureLength; /* including the id byte. */
    USHORT PreparsedLength;
    PUCHAR Preparsed;
} HIDP_COLLECTION;

typedef struct HIDP_REPORT_ID {
    UCHAR ReportId, Collection;
    USHORT InputLength, OutputLength, FeatureLength;
} HIDP_REPORT_ID;

typedef struct HIDP_PARSE {
    ULONG Collections;
    HIDP_COLLECTION *Collection;
    ULONG ReportIds;
    HIDP_REPORT_ID *ReportId;
    ULONG BreakOffset, ErrorCode; /* where and why a descriptor was refused. */
} HIDP_PARSE;

NTSTATUS HidpParseDescriptor(const UCHAR *descriptor, ULONG length, HIDP_PARSE *out);
void HidpFreeParse(HIDP_PARSE *parse);
void IopInitializePads(void);
/* camera.c: the host's cameras, their devices and streams. */
void IopInitializeCameras(void);
void IopStartCameras(void);
NTSTATUS IopCreateFile(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK iosb,
                       ULONG file_attributes, ULONG share, ULONG disposition, ULONG options, KPROCESSOR_MODE mode);
void IopPostCompletion(PFILE_OBJECT file, PVOID apc_context, NTSTATUS status, ULONG_PTR information, BOOLEAN synchronous);
void IopSignalFile(PFILE_OBJECT file);
NTSTATUS IopSetCompletion(PFILE_OBJECT file, HANDLE port, PVOID key);
void IopReleaseCompletion(PFILE_OBJECT file);
NTSTATUS IoQueryFileSize(PFILE_OBJECT file, ULONG64 *size);
NTSTATUS MimeFsDriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry);

/* ------------------------------------------------------------------ ex */

extern POBJECT_TYPE ExEventType;
extern POBJECT_TYPE ExMutantType;
extern POBJECT_TYPE ExSemaphoreType;
extern POBJECT_TYPE ExTimerType;
extern POBJECT_TYPE MmSectionType;
extern KUSER_SHARED_DATA *SharedUserData;
extern ULONG64 KeBootFiletime;

/* Preserve a relative timeout's original deadline across retries. */
static inline PLARGE_INTEGER KiWaitDeadline(PLARGE_INTEGER timeout, PLARGE_INTEGER absolute)
{
    if (!timeout || timeout->QuadPart >= 0)
        return timeout;
    ULONG64 now = KeBootFiletime + KiQueryInterruptTime();
    ULONG64 interval = 0ull - (ULONG64)timeout->QuadPart;
    absolute->QuadPart = interval > (ULONG64)0x7fffffffffffffffULL - now ? 0x7fffffffffffffffULL : (LONGLONG)(now + interval);
    return absolute;
}
/* ex/timezone.c: the clock offset follows the zone's daylight time rules. */
void ExInitializeTimeZone(void);
NTSTATUS ExQueryTimeZoneInformation(PVOID info, ULONG length, PULONG returned);
NTSTATUS ExQueryDynamicTimeZoneInformation(PVOID info, ULONG length, PULONG returned);
ULONG PsGetDeviceImagePath(PEPROCESS process, PWCHAR out, ULONG capacity);
void MmGetSectionImageInformation(PSECTION s, SECTION_IMAGE_INFORMATION *image);
/* the guard below a thread's committed stack, three pages as RtlCreateUserStack makes it. */
#define MI_STACK_GUARD_SIZE (3 * PAGE_SIZE)
void PsWin32TimeChange(void);
/* cm/boot.c: copies the zone's rules for a year into the key the kernel reads. */
void CmRefreshTimeZoneRules(ULONG year);

void ExInitialize(void);
void ExpInitializeAtoms(void);
void ExpInitializeWnf(void);
void ExpInitializeEtw(void);
NTSTATUS ExpEtwTraceControl(PVOID in, ULONG in_len, PVOID out, ULONG out_len);
void ExpInitializeErrorPort(void);
NTSTATUS ExpSetErrorPort(PVOID info, ULONG length);
void DbgkReportError(PEXCEPTION_RECORD record);
/* dbgk/debug.c: user mode debugging. */
extern POBJECT_TYPE DbgkDebugObjectType;
extern const ULONG DbgkObjectSize;
void DbgkInitialize(void);
void DbgkInitializeObject(PVOID body, ULONG flags);
void DbgkCloseObject(PEPROCESS owner, PVOID object, ULONG handle_count);
void DbgkCreateThread(void);
void DbgkExitThread(NTSTATUS status, BOOLEAN last);
void DbgkMapViewOfSection(PVOID base);
void DbgkUnMapViewOfSection(PVOID base);
BOOLEAN DbgkForwardException(PEXCEPTION_RECORD record, BOOLEAN second_chance);
NTSTATUS DbgkSetProcessDebugObject(PEPROCESS process, HANDLE handle, BOOLEAN no_inherit);
void DbgkInheritDebugPort(PEPROCESS process, PEPROCESS parent);
void DbgkProcessDelete(PEPROCESS process);
/* ex/firmware.c: the variable store of the firmware, and the firmware type system information reports. */
void ExpInitializeFirmware(void);
extern ULONG ExpFirmwareType;
void ExUpdateSystemTime(void);
NTSTATUS ExWaitHandles(ULONG count, const HANDLE *handles, WAIT_TYPE type, BOOLEAN alertable,
                       PLARGE_INTEGER timeout, KPROCESSOR_MODE mode);

/* ------------------------------------------------------------------ mime session */

void MiSessionInitialize(void);
void MimeSessionInterrupt(ULONG bits);
void MimeSessionProcessExited(PEPROCESS process);
void MimeSessionUserProgram(PEPROCESS process, PEPROCESS parent);
void MimeSessionAdoptUserProgram(PEPROCESS process);
void ExStartupFinishRestart(void);
void ExStartupRunOnce(void);
void MimeSessionUserProgramGone(PEPROCESS process);
void MimeSendDebugOutput(PEPROCESS process, const char *text, SIZE_T length);
void MimeSendConsole(ULONG type, ULONG64 request, ULONG value, const void *data, ULONG length);

/* io/console.c: the console driver. */
void IopInitializeConsole(void);
void IopInitializeConsoleDevice(void);
MIME_CONSOLE *ConsoleCreate(ULONG64 request, ULONG run_flags, ULONG size, ULONG cursor);
MIME_CONSOLE *ConsoleCreateNew(void);
/* what a console window starts with: the startup information of the process that asked for it. */
typedef struct CON_STARTUP {
    ULONG Flags; /* STARTF_ */
    ULONG ShowWindow;
    LONG X, Y;
    ULONG SizeX, SizeY;
    ULONG CountCharsX, CountCharsY;
    ULONG FillAttribute;
} CON_STARTUP;
MIME_CONSOLE *ConsoleCreateWindow(const CON_STARTUP *startup);
void ConsoleStartHost(MIME_CONSOLE *console, PEPROCESS parent);
NTSTATUS PsStartConsoleHost(PEPROCESS parent, ULONG64 console, PULONG pid);
NTSTATUS PsStartHardErrorBox(PVOID request, USHORT size, PEPROCESS *process, PETHREAD *thread);
void ConsoleSetHint(PEPROCESS process, MIME_CONSOLE *console);
void ConsoleInitialTitle(MIME_CONSOLE *console, PCUNICODE_STRING title);
MIME_CONSOLE *ConsoleOfPtyHandle(HANDLE handle);
void ConsoleDereference(MIME_CONSOLE *console);
NTSTATUS ConsoleAttach(PEPROCESS process, MIME_CONSOLE *console);
void ConsoleDetach(PEPROCESS process);
void ConsoleProcessExit(PEPROCESS process);
void ConsoleHostInput(ULONG64 request, const UCHAR *data, ULONG length);
void ConsoleHostEvent(ULONG64 request, ULONG event);
void ConsoleHostSize(ULONG64 request, ULONG size);
extern KEVENT MimeInputReadyEvent;
extern KEVENT MimeGpuEvent;

/* system services. */
void KiInitializeSystemServices(void);

#endif
