#include "fsrtl.h"

/*
 * mapping control blocks: which logical sectors back the virtual sectors of a stream. as in windows the runs are
 * pairs of 64 bit values, the virtual sector after the run and the logical sector of its start, -1 for a hole; they
 * cover the stream from sector 0 without a gap, contiguous runs are joined and no hole ends the list. the array
 * starts at 15 pairs and doubles, by 2048 pairs past 2048.
 */
#define STATUS_UNSUCCESSFUL_ ((NTSTATUS)0xC0000001L)
#define MCB_HOLE (~0ull)
#define MCB_MAX_SECTOR (MCB_HOLE >> 1)
#define MCB_FIRST_PAIRS 15
#define MCB_TAG KI_TAG('F', 'S', 'm', 'i')

typedef struct {
    ULONG64 NextVbn;
    ULONG64 Lbn;
} MAPPING_PAIR;

#define MCB_RAISE MCB_FLAG_RAISE_ON_ALLOCATION_FAILURE
#define PAIRS(m) ((MAPPING_PAIR *)(m)->Mapping)

static ULONG64 run_start(const BASE_MCB *m, ULONG i)
{
    return i ? PAIRS(m)[i - 1].NextVbn : 0;
}

/* the run holding a sector, if the runs reach it. */
static BOOLEAN find_run(const BASE_MCB *m, ULONG64 vbn, ULONG *index)
{
    LONG low = 0, high = (LONG)m->PairCount - 1;
    while (low <= high) {
        ULONG mid = (ULONG)low + ((ULONG)high - (ULONG)low) / 2;
        if (vbn < run_start(m, mid))
            high = (LONG)mid - 1;
        else if (vbn > PAIRS(m)[mid].NextVbn - 1)
            low = (LONG)mid + 1;
        else {
            *index = mid;
            return TRUE;
        }
    }
    return FALSE;
}

static PVOID allocate_pairs(const BASE_MCB *m, ULONG pairs)
{
    return ExAllocatePoolWithTag((POOL_TYPE)m->PoolType, pairs * sizeof(MAPPING_PAIR), MCB_TAG);
}

/* room for more pairs, growing the array as windows grows it. */
static NTSTATUS reserve(BASE_MCB *m, ULONG more)
{
    if (m->PairCount > 0x7ffff000u - more)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (m->PairCount + more <= m->MaximumPairCount)
        return STATUS_SUCCESS;
    ULONG pairs = m->MaximumPairCount;
    while (pairs < m->PairCount + more)
        pairs = pairs >= 2048 ? pairs + 2048 : pairs * 2;
    MAPPING_PAIR *mapping = allocate_pairs(m, pairs);
    if (!mapping) {
        if (m->Flags & MCB_RAISE)
            ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    memcpy(mapping, m->Mapping, m->PairCount * sizeof(MAPPING_PAIR));
    ExFreePool(m->Mapping);
    m->Mapping = mapping;
    m->MaximumPairCount = pairs;
    return STATUS_SUCCESS;
}

/* joins runs that continue each other and drops the holes at the end. */
static void normalize(BASE_MCB *m)
{
    ULONG out = 0;
    for (ULONG i = 0; i < m->PairCount; i++) {
        if (out && (PAIRS(m)[out - 1].Lbn == MCB_HOLE ? PAIRS(m)[i].Lbn == MCB_HOLE
                                                         : PAIRS(m)[i].Lbn != MCB_HOLE &&
                                                               PAIRS(m)[i].Lbn == PAIRS(m)[out - 1].Lbn +
                                                                                        (PAIRS(m)[out - 1].NextVbn -
                                                                                         run_start(m, out - 1)))) {
            PAIRS(m)[out - 1].NextVbn = PAIRS(m)[i].NextVbn;
            continue;
        }
        PAIRS(m)[out++] = PAIRS(m)[i];
    }
    m->PairCount = out;
    while (m->PairCount && PAIRS(m)[m->PairCount - 1].Lbn == MCB_HOLE)
        m->PairCount--;
}

/* gives the sectors from vbn to end the mapping starting at lbn, or a hole, over whatever they had. */
static NTSTATUS assign(BASE_MCB *m, ULONG64 vbn, ULONG64 end, ULONG64 lbn)
{
    NTSTATUS status = reserve(m, 3);
    if (!NT_SUCCESS(status))
        return status;
    ULONG64 total = m->PairCount ? PAIRS(m)[m->PairCount - 1].NextVbn : 0;
    ULONG first = 0, last;
    while (first < m->PairCount && PAIRS(m)[first].NextVbn <= vbn)
        first++;
    last = first;
    while (last < m->PairCount && PAIRS(m)[last].NextVbn <= end)
        last++;
    MAPPING_PAIR insert[3];
    ULONG n = 0;
    if (first < m->PairCount && run_start(m, first) < vbn)
        insert[n++] = (MAPPING_PAIR){vbn, PAIRS(m)[first].Lbn};
    else if (vbn > total)
        insert[n++] = (MAPPING_PAIR){vbn, MCB_HOLE};
    insert[n++] = (MAPPING_PAIR){end, lbn};
    if (last < m->PairCount && run_start(m, last) < end) {
        MAPPING_PAIR *r = &PAIRS(m)[last];
        if (r->Lbn != MCB_HOLE)
            r->Lbn += end - run_start(m, last);
    }
    /* the pairs first..last are replaced by the new ones; a run split at end keeps its own pair after them. */
    ULONG removed = last - first;
    memmove(&PAIRS(m)[first + n], &PAIRS(m)[last], (m->PairCount - last) * sizeof(MAPPING_PAIR));
    memcpy(&PAIRS(m)[first], insert, n * sizeof(MAPPING_PAIR));
    m->PairCount = m->PairCount - removed + n;
    normalize(m);
    return STATUS_SUCCESS;
}

BOOLEAN NTAPI FsRtlInitializeBaseMcbEx(PBASE_MCB mcb, POOL_TYPE pool, USHORT flags)
{
    mcb->PairCount = 0;
    mcb->PoolType = (USHORT)pool;
    mcb->Flags = flags;
    mcb->Mapping = allocate_pairs(mcb, MCB_FIRST_PAIRS);
    if (!mcb->Mapping) {
        if (flags & MCB_RAISE)
            ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
        return FALSE;
    }
    mcb->MaximumPairCount = MCB_FIRST_PAIRS;
    return TRUE;
}

void NTAPI FsRtlInitializeBaseMcb(PBASE_MCB mcb, POOL_TYPE pool)
{
    FsRtlInitializeBaseMcbEx(mcb, pool, MCB_RAISE);
}

void NTAPI FsRtlUninitializeBaseMcb(PBASE_MCB mcb)
{
    if (mcb->Mapping)
        ExFreePool(mcb->Mapping);
    mcb->Mapping = nullptr;
}

void NTAPI FsRtlResetBaseMcb(PBASE_MCB mcb)
{
    mcb->PairCount = 0;
}

ULONG NTAPI FsRtlNumberOfRunsInBaseMcb(PBASE_MCB mcb)
{
    return mcb->PairCount;
}

/* a run that agrees with what is already mapped adds what is new; one that maps a sector elsewhere fails. */
NTSTATUS NTAPI FsRtlAddBaseMcbEntryEx(PBASE_MCB mcb, LONGLONG vbn, LONGLONG lbn, LONGLONG count)
{
    if (vbn < 0 || lbn < 0 || count <= 0 || (ULONG64)count > MCB_MAX_SECTOR - (ULONG64)vbn ||
        (ULONG64)(count - 1) > MCB_MAX_SECTOR - (ULONG64)lbn)
        return STATUS_UNSUCCESSFUL_;
    ULONG64 v = vbn, l = lbn, end = v + count;
    for (ULONG i = 0; i < mcb->PairCount; i++) {
        ULONG64 start = run_start(mcb, i), next = PAIRS(mcb)[i].NextVbn;
        if (next <= v || start >= end || PAIRS(mcb)[i].Lbn == MCB_HOLE)
            continue;
        if (PAIRS(mcb)[i].Lbn - start != l - v)
            return STATUS_UNSUCCESSFUL_;
    }
    return assign(mcb, v, end, l);
}

BOOLEAN NTAPI FsRtlAddBaseMcbEntry(PBASE_MCB mcb, LONGLONG vbn, LONGLONG lbn, LONGLONG count)
{
    return NT_SUCCESS(FsRtlAddBaseMcbEntryEx(mcb, vbn, lbn, count));
}

BOOLEAN NTAPI FsRtlRemoveBaseMcbEntry(PBASE_MCB mcb, LONGLONG vbn, LONGLONG count)
{
    if (count <= 0 || !mcb->PairCount)
        return TRUE;
    if (vbn < 0)
        return FALSE;
    ULONG64 v = vbn, total = PAIRS(mcb)[mcb->PairCount - 1].NextVbn;
    if (v >= total)
        return TRUE;
    ULONG64 end = v + count > total ? total : v + count;
    return NT_SUCCESS(assign(mcb, v, end, MCB_HOLE));
}

/* everything from the sector on is dropped, and a hole left at the end with it. */
void NTAPI FsRtlTruncateBaseMcb(PBASE_MCB mcb, LONGLONG vbn)
{
    if (vbn < 0)
        return;
    ULONG64 v = vbn;
    ULONG index;
    if (!v) {
        mcb->PairCount = 0;
        return;
    }
    if (!mcb->PairCount || !find_run(mcb, v - 1, &index))
        return;
    if (PAIRS(mcb)[index].Lbn == MCB_HOLE) {
        mcb->PairCount = index;
    } else {
        mcb->PairCount = index + 1;
        if (PAIRS(mcb)[index].NextVbn > v)
            PAIRS(mcb)[index].NextVbn = v;
    }
}

/* the runs from the sector on move up by the amount, a hole opening where they were. */
BOOLEAN NTAPI FsRtlSplitBaseMcb(PBASE_MCB mcb, LONGLONG vbn, LONGLONG amount)
{
    if (vbn < 0 || amount <= 0 || !mcb->PairCount ||
        (ULONG64)amount > MCB_MAX_SECTOR - PAIRS(mcb)[mcb->PairCount - 1].NextVbn)
        return FALSE;
    ULONG64 v = vbn, a = amount;
    ULONG index;
    if (!find_run(mcb, v, &index))
        return FALSE;
    ULONG64 start = run_start(mcb, index);
    ULONG from;
    if (PAIRS(mcb)[index].Lbn == MCB_HOLE) {
        from = index;
    } else if (start == v && index && PAIRS(mcb)[index - 1].Lbn == MCB_HOLE) {
        from = index - 1;
    } else if (start == v) {
        if (!NT_SUCCESS(reserve(mcb, 1)))
            return FALSE;
        memmove(&PAIRS(mcb)[index + 1], &PAIRS(mcb)[index], (mcb->PairCount - index) * sizeof(MAPPING_PAIR));
        mcb->PairCount++;
        PAIRS(mcb)[index] = (MAPPING_PAIR){v, MCB_HOLE};
        from = index;
    } else {
        if (!NT_SUCCESS(reserve(mcb, 2)))
            return FALSE;
        memmove(&PAIRS(mcb)[index + 2], &PAIRS(mcb)[index], (mcb->PairCount - index) * sizeof(MAPPING_PAIR));
        mcb->PairCount += 2;
        ULONG64 lbn = PAIRS(mcb)[index].Lbn;
        PAIRS(mcb)[index] = (MAPPING_PAIR){v, lbn};
        PAIRS(mcb)[index + 1] = (MAPPING_PAIR){v, MCB_HOLE};
        PAIRS(mcb)[index + 2].Lbn = lbn + (v - start);
        from = index + 1;
    }
    for (ULONG i = from; i < mcb->PairCount; i++)
        PAIRS(mcb)[i].NextVbn += a;
    return TRUE;
}

static LONGLONG widen(ULONG64 lbn)
{
    return lbn == MCB_HOLE ? (LONGLONG)-1 : (LONGLONG)lbn;
}

BOOLEAN NTAPI FsRtlLookupBaseMcbEntry(PBASE_MCB mcb, LONGLONG vbn, PLONGLONG lbn, PLONGLONG count_from_lbn,
                                      PLONGLONG starting_lbn, PLONGLONG count_from_starting, PULONG index)
{
    ULONG64 v = (ULONG64)vbn;
    ULONG i;
    if (!find_run(mcb, v, &i))
        return FALSE;
    MAPPING_PAIR *r = &PAIRS(mcb)[i];
    ULONG64 start = run_start(mcb, i);
    if (lbn)
        *lbn = r->Lbn == MCB_HOLE ? -1 : (LONGLONG)(v + r->Lbn - start);
    if (count_from_lbn)
        *count_from_lbn = r->NextVbn - v;
    if (starting_lbn)
        *starting_lbn = widen(r->Lbn);
    if (count_from_starting)
        *count_from_starting = r->NextVbn - start;
    if (index)
        *index = i;
    return TRUE;
}

/* the last sector of the last run; windows hands a hole's logical sector back as 0xFFFFFFFF here. */
BOOLEAN NTAPI FsRtlLookupLastBaseMcbEntry(PBASE_MCB mcb, PLONGLONG vbn, PLONGLONG lbn)
{
    if (!mcb->PairCount)
        return FALSE;
    ULONG i = mcb->PairCount - 1;
    MAPPING_PAIR *r = &PAIRS(mcb)[i];
    *lbn = r->Lbn == MCB_HOLE ? (LONGLONG)MCB_HOLE : (LONGLONG)(r->Lbn + r->NextVbn - run_start(mcb, i) - 1);
    *vbn = (LONGLONG)(r->NextVbn - 1);
    return TRUE;
}

BOOLEAN NTAPI FsRtlLookupLastBaseMcbEntryAndIndex(PBASE_MCB mcb, PLONGLONG vbn, PLONGLONG lbn, PULONG index)
{
    if (!mcb->PairCount)
        return FALSE;
    ULONG i = mcb->PairCount - 1;
    MAPPING_PAIR *r = &PAIRS(mcb)[i];
    *lbn = r->Lbn == MCB_HOLE ? -1 : widen(r->Lbn + r->NextVbn - run_start(mcb, i) - 1);
    *vbn = widen(r->NextVbn - 1);
    *index = i;
    return TRUE;
}

BOOLEAN NTAPI FsRtlGetNextBaseMcbEntry(PBASE_MCB mcb, ULONG run, PLONGLONG vbn, PLONGLONG lbn, PLONGLONG count)
{
    if (run >= mcb->PairCount)
        return FALSE;
    ULONG64 start = run_start(mcb, run);
    *vbn = widen(start);
    *lbn = widen(PAIRS(mcb)[run].Lbn);
    *count = PAIRS(mcb)[run].NextVbn - start;
    return TRUE;
}

/* the large forms keep a fast mutex of their own around the same calls. */
void NTAPI FsRtlInitializeLargeMcb(PLARGE_MCB mcb, POOL_TYPE pool)
{
    if (!FsRtlInitializeBaseMcbEx(&mcb->BaseMcb, pool, 0))
        ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
    mcb->GuardedMutex = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(FAST_MUTEX), KI_TAG('F', 's', 'F', 'm'));
    if (!mcb->GuardedMutex) {
        FsRtlUninitializeBaseMcb(&mcb->BaseMcb);
        ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
    }
    ExInitializeFastMutex(mcb->GuardedMutex);
}

void NTAPI FsRtlUninitializeLargeMcb(PLARGE_MCB mcb)
{
    if (mcb->GuardedMutex) {
        ExFreePool(mcb->GuardedMutex);
        mcb->GuardedMutex = nullptr;
    }
    FsRtlUninitializeBaseMcb(&mcb->BaseMcb);
}

#define LOCKED(mcb, expression)                                                                                        \
    ({                                                                                                                 \
        ExAcquireFastMutex((mcb)->GuardedMutex);                                                                       \
        __auto_type result_ = (expression);                                                                            \
        ExReleaseFastMutex((mcb)->GuardedMutex);                                                                       \
        result_;                                                                                                       \
    })

void NTAPI FsRtlResetLargeMcb(PLARGE_MCB mcb, BOOLEAN self_synchronized)
{
    if (self_synchronized) {
        mcb->BaseMcb.PairCount = 0;
        return;
    }
    ExAcquireFastMutex(mcb->GuardedMutex);
    mcb->BaseMcb.PairCount = 0;
    ExReleaseFastMutex(mcb->GuardedMutex);
}

ULONG NTAPI FsRtlNumberOfRunsInLargeMcb(PLARGE_MCB mcb)
{
    return LOCKED(mcb, mcb->BaseMcb.PairCount);
}

BOOLEAN NTAPI FsRtlAddLargeMcbEntry(PLARGE_MCB mcb, LONGLONG vbn, LONGLONG lbn, LONGLONG count)
{
    return LOCKED(mcb, FsRtlAddBaseMcbEntry(&mcb->BaseMcb, vbn, lbn, count));
}

void NTAPI FsRtlRemoveLargeMcbEntry(PLARGE_MCB mcb, LONGLONG vbn, LONGLONG count)
{
    LOCKED(mcb, FsRtlRemoveBaseMcbEntry(&mcb->BaseMcb, vbn, count));
}

void NTAPI FsRtlTruncateLargeMcb(PLARGE_MCB mcb, LONGLONG vbn)
{
    ExAcquireFastMutex(mcb->GuardedMutex);
    FsRtlTruncateBaseMcb(&mcb->BaseMcb, vbn);
    ExReleaseFastMutex(mcb->GuardedMutex);
}

BOOLEAN NTAPI FsRtlSplitLargeMcb(PLARGE_MCB mcb, LONGLONG vbn, LONGLONG amount)
{
    return LOCKED(mcb, FsRtlSplitBaseMcb(&mcb->BaseMcb, vbn, amount));
}

BOOLEAN NTAPI FsRtlLookupLargeMcbEntry(PLARGE_MCB mcb, LONGLONG vbn, PLONGLONG lbn, PLONGLONG count_from_lbn,
                                       PLONGLONG starting_lbn, PLONGLONG count_from_starting, PULONG index)
{
    return LOCKED(mcb, FsRtlLookupBaseMcbEntry(&mcb->BaseMcb, vbn, lbn, count_from_lbn, starting_lbn,
                                               count_from_starting, index));
}

BOOLEAN NTAPI FsRtlLookupLastLargeMcbEntry(PLARGE_MCB mcb, PLONGLONG vbn, PLONGLONG lbn)
{
    return LOCKED(mcb, FsRtlLookupLastBaseMcbEntry(&mcb->BaseMcb, vbn, lbn));
}

BOOLEAN NTAPI FsRtlLookupLastLargeMcbEntryAndIndex(PLARGE_MCB mcb, PLONGLONG vbn, PLONGLONG lbn, PULONG index)
{
    return LOCKED(mcb, FsRtlLookupLastBaseMcbEntryAndIndex(&mcb->BaseMcb, vbn, lbn, index));
}

BOOLEAN NTAPI FsRtlGetNextLargeMcbEntry(PLARGE_MCB mcb, ULONG run, PLONGLONG vbn, PLONGLONG lbn, PLONGLONG count)
{
    return LOCKED(mcb, FsRtlGetNextBaseMcbEntry(&mcb->BaseMcb, run, vbn, lbn, count));
}

/* the old 32 bit form over a large mapping, a hole read as logical sector 0. */
void NTAPI FsRtlInitializeMcb(PMCB mcb, POOL_TYPE pool)
{
    FsRtlInitializeLargeMcb(&mcb->DummyFieldThatSizesThisStructureCorrectly, pool);
}

void NTAPI FsRtlUninitializeMcb(PMCB mcb)
{
    FsRtlUninitializeLargeMcb(&mcb->DummyFieldThatSizesThisStructureCorrectly);
}

void NTAPI FsRtlTruncateMcb(PMCB mcb, ULONG vbn)
{
    FsRtlTruncateLargeMcb(&mcb->DummyFieldThatSizesThisStructureCorrectly, vbn);
}

BOOLEAN NTAPI FsRtlAddMcbEntry(PMCB mcb, ULONG vbn, ULONG lbn, ULONG count)
{
    return FsRtlAddLargeMcbEntry(&mcb->DummyFieldThatSizesThisStructureCorrectly, vbn, lbn, count);
}

void NTAPI FsRtlRemoveMcbEntry(PMCB mcb, ULONG vbn, ULONG count)
{
    FsRtlRemoveLargeMcbEntry(&mcb->DummyFieldThatSizesThisStructureCorrectly, vbn, count);
}

ULONG NTAPI FsRtlNumberOfRunsInMcb(PMCB mcb)
{
    return FsRtlNumberOfRunsInLargeMcb(&mcb->DummyFieldThatSizesThisStructureCorrectly);
}

BOOLEAN NTAPI FsRtlLookupMcbEntry(PMCB mcb, ULONG vbn, PULONG lbn, PULONG count, PULONG index)
{
    LONGLONG l = 0, n = 0;
    if (!FsRtlLookupLargeMcbEntry(&mcb->DummyFieldThatSizesThisStructureCorrectly, vbn, &l, count ? &n : nullptr,
                                  nullptr, nullptr, index))
        return FALSE;
    *lbn = l == -1 ? 0 : (ULONG)l;
    if (count)
        *count = (ULONG)n;
    return TRUE;
}

BOOLEAN NTAPI FsRtlLookupLastMcbEntry(PMCB mcb, PULONG vbn, PULONG lbn)
{
    LONGLONG v = 0, l = 0;
    if (!FsRtlLookupLastLargeMcbEntry(&mcb->DummyFieldThatSizesThisStructureCorrectly, &v, &l))
        return FALSE;
    *vbn = (ULONG)v;
    *lbn = l == -1 ? 0 : (ULONG)l;
    return TRUE;
}

BOOLEAN NTAPI FsRtlGetNextMcbEntry(PMCB mcb, ULONG run, PULONG vbn, PULONG lbn, PULONG count)
{
    LONGLONG v = 0, l = 0, n = 0;
    if (!FsRtlGetNextLargeMcbEntry(&mcb->DummyFieldThatSizesThisStructureCorrectly, run, &v, &l, &n))
        return FALSE;
    *vbn = (ULONG)v;
    *lbn = l == -1 ? 0 : (ULONG)l;
    *count = (ULONG)n;
    return TRUE;
}
