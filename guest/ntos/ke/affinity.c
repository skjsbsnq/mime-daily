#include "../ntos.h"

/*
 * the processor sets of the wdk over the one group mime has: a processor's index is its number in group 0, so the
 * index to group and bit table of windows is the index itself, split at 64.
 */
typedef struct {
    USHORT Count;
    USHORT Size;
    ULONG Reserved;
    KAFFINITY Bitmap[];
} KAFFINITY_EX, *PKAFFINITY_EX;

typedef struct _KI_GROUP_AFFINITY {
    KAFFINITY Mask;
    USHORT Group;
    USHORT Reserved[3];
} KI_GROUP_AFFINITY, *PKI_GROUP_AFFINITY;

/* KE_PROCESSOR_ENUMERATION_CONTEXT: the set walked, the bits of the group left, the group. */
typedef struct _KI_ENUMERATION_CONTEXT {
    PKAFFINITY_EX Affinity;
    KAFFINITY Mask;
    USHORT Group;
} KI_ENUMERATION_CONTEXT;
MIME_STATIC_ASSERT(sizeof(KI_ENUMERATION_CONTEXT) == 0x18, "KE_PROCESSOR_ENUMERATION_CONTEXT");

#define AFFINITY_EX_LEGACY_SIZE 20
#define INVALID_PROCESSOR_INDEX 0xFFFFFFFF
#define STATUS_NO_MORE_ENTRIES_ ((NTSTATUS)0xC0000225L)

static KAFFINITY active_mask(void)
{
    return KiAllProcessors();
}

static ULONG index_group(ULONG index)
{
    return index >> 6;
}

static ULONG index_bit(ULONG index)
{
    return index & 63;
}

static ULONG group_index(USHORT group, ULONG bit)
{
    return (ULONG)group << 6 | bit;
}

/* ------------------------------------------------------------------ KAFFINITY_EX */

void NTAPI KeInitializeAffinityEx(PKAFFINITY_EX affinity)
{
    affinity->Count = 1;
    affinity->Size = AFFINITY_EX_LEGACY_SIZE;
    affinity->Reserved = 0;
    memset(affinity->Bitmap, 0, AFFINITY_EX_LEGACY_SIZE * sizeof(KAFFINITY));
}

void NTAPI KeInitializeAffinityEx2(PKAFFINITY_EX affinity, USHORT size)
{
    affinity->Size = size;
    affinity->Count = size ? 1 : 0;
    affinity->Reserved = 0;
    memset(affinity->Bitmap, 0, size * sizeof(KAFFINITY));
}

void NTAPI KeReinitializeAffinityEx(PKAFFINITY_EX affinity)
{
    memset(affinity->Bitmap, 0, affinity->Count * sizeof(KAFFINITY));
    affinity->Count = affinity->Size ? 1 : 0;
}

ULONG NTAPI KeSizeOfAffinityEx(USHORT size)
{
    return size * sizeof(KAFFINITY) + 8;
}

static void copy_affinity(PKAFFINITY_EX to, USHORT size, const KAFFINITY_EX *from)
{
    USHORT count = from->Count < size ? from->Count : size;
    to->Size = size;
    to->Count = count;
    to->Reserved = 0;
    USHORT i = 0;
    for (; i < count; i++)
        to->Bitmap[i] = from->Bitmap[i];
    for (; i < size; i++)
        to->Bitmap[i] = 0;
}

void NTAPI KeCopyAffinityEx(PKAFFINITY_EX to, PKAFFINITY_EX from)
{
    copy_affinity(to, AFFINITY_EX_LEGACY_SIZE, from);
}

void NTAPI KeCopyAffinityEx2(PKAFFINITY_EX to, PKAFFINITY_EX from)
{
    copy_affinity(to, to->Size, from);
}

/* the and of two sets, TRUE when it is not empty; with no result only the answer. */
static BOOLEAN and_affinity(const KAFFINITY_EX *a, const KAFFINITY_EX *b, PKAFFINITY_EX result, USHORT size)
{
    USHORT count = a->Count < b->Count ? a->Count : b->Count;
    BOOLEAN any = FALSE;
    if (!result) {
        for (USHORT i = 0; i < count; i++)
            if (a->Bitmap[i] & b->Bitmap[i])
                return TRUE;
        return FALSE;
    }
    if (count > size)
        count = size;
    result->Size = size;
    result->Count = count;
    result->Reserved = 0;
    USHORT i = 0;
    for (; i < count; i++) {
        result->Bitmap[i] = a->Bitmap[i] & b->Bitmap[i];
        any |= result->Bitmap[i] != 0;
    }
    for (; i < size; i++)
        result->Bitmap[i] = 0;
    return any;
}

BOOLEAN NTAPI KeAndAffinityEx(PKAFFINITY_EX a, PKAFFINITY_EX b, PKAFFINITY_EX result)
{
    return and_affinity(a, b, result, AFFINITY_EX_LEGACY_SIZE);
}

BOOLEAN NTAPI KeAndAffinityEx2(PKAFFINITY_EX a, PKAFFINITY_EX b, PKAFFINITY_EX result)
{
    return and_affinity(a, b, result, result ? result->Size : 0);
}

static BOOLEAN or_affinity(const KAFFINITY_EX *a, const KAFFINITY_EX *b, PKAFFINITY_EX result, USHORT size)
{
    const KAFFINITY_EX *longer = a->Count >= b->Count ? a : b;
    USHORT common = a->Count < b->Count ? a->Count : b->Count;
    BOOLEAN any = FALSE;
    if (!result) {
        for (USHORT i = 0; i < longer->Count; i++)
            if ((i < common ? a->Bitmap[i] | b->Bitmap[i] : longer->Bitmap[i]) != 0)
                return TRUE;
        return FALSE;
    }
    USHORT count = longer->Count < size ? longer->Count : size;
    result->Size = size;
    result->Count = count;
    result->Reserved = 0;
    USHORT i = 0;
    for (; i < count; i++) {
        result->Bitmap[i] = i < common ? a->Bitmap[i] | b->Bitmap[i] : longer->Bitmap[i];
        any |= result->Bitmap[i] != 0;
    }
    for (; i < size; i++)
        result->Bitmap[i] = 0;
    return any;
}

BOOLEAN NTAPI KeOrAffinityEx(PKAFFINITY_EX a, PKAFFINITY_EX b, PKAFFINITY_EX result)
{
    return or_affinity(a, b, result, AFFINITY_EX_LEGACY_SIZE);
}

BOOLEAN NTAPI KeOrAffinityEx2(PKAFFINITY_EX a, PKAFFINITY_EX b, PKAFFINITY_EX result)
{
    return or_affinity(a, b, result, result ? result->Size : 0);
}

/* a without b, TRUE when something is left. */
static BOOLEAN subtract_affinity(const KAFFINITY_EX *a, const KAFFINITY_EX *b, PKAFFINITY_EX result, USHORT size)
{
    USHORT common = a->Count < b->Count ? a->Count : b->Count;
    BOOLEAN any = FALSE;
    if (!result) {
        for (USHORT i = 0; i < a->Count; i++)
            if ((i < common ? a->Bitmap[i] & ~b->Bitmap[i] : a->Bitmap[i]) != 0)
                return TRUE;
        return FALSE;
    }
    USHORT count = a->Count < size ? a->Count : size;
    result->Size = size;
    result->Count = count;
    result->Reserved = 0;
    USHORT i = 0;
    for (; i < count; i++) {
        result->Bitmap[i] = i < common ? a->Bitmap[i] & ~b->Bitmap[i] : a->Bitmap[i];
        any |= result->Bitmap[i] != 0;
    }
    for (; i < size; i++)
        result->Bitmap[i] = 0;
    return any;
}

BOOLEAN NTAPI KeSubtractAffinityEx(PKAFFINITY_EX a, PKAFFINITY_EX b, PKAFFINITY_EX result)
{
    return subtract_affinity(a, b, result, AFFINITY_EX_LEGACY_SIZE);
}

BOOLEAN NTAPI KeSubtractAffinityEx2(PKAFFINITY_EX a, PKAFFINITY_EX b, PKAFFINITY_EX result)
{
    return subtract_affinity(a, b, result, result ? result->Size : 0);
}

/* every group of the result is used, the groups past the source's all set. */
static void complement_affinity(PKAFFINITY_EX result, USHORT size, const KAFFINITY_EX *from)
{
    USHORT count = from->Count < size ? from->Count : size;
    USHORT i = 0;
    for (; i < count; i++)
        result->Bitmap[i] = ~from->Bitmap[i];
    result->Reserved = 0;
    result->Count = size;
    result->Size = size;
    for (; i < size; i++)
        result->Bitmap[i] = ~0ull;
}

void NTAPI KeComplementAffinityEx(PKAFFINITY_EX result, PKAFFINITY_EX from)
{
    complement_affinity(result, AFFINITY_EX_LEGACY_SIZE, from);
}

void NTAPI KeComplementAffinityEx2(PKAFFINITY_EX result, PKAFFINITY_EX from)
{
    complement_affinity(result, result->Size, from);
}

void NTAPI KeAddProcessorAffinityEx(PKAFFINITY_EX affinity, ULONG index)
{
    ULONG group = index_group(index);
    if (affinity->Count <= group) {
        if (affinity->Size <= group)
            return;
        affinity->Count = group + 1;
    }
    affinity->Bitmap[group] |= 1ull << index_bit(index);
}

void NTAPI KeRemoveProcessorAffinityEx(PKAFFINITY_EX affinity, ULONG index)
{
    ULONG group = index_group(index);
    if (affinity->Count > group)
        affinity->Bitmap[group] &= ~(1ull << index_bit(index));
}

BOOLEAN NTAPI KeCheckProcessorAffinityEx(PKAFFINITY_EX affinity, ULONG index)
{
    ULONG group = index_group(index);
    return group < affinity->Count && (affinity->Bitmap[group] >> index_bit(index) & 1);
}

/* the processor's bit set or cleared at once, TRUE when it was set before. */
BOOLEAN NTAPI KeInterlockedSetProcessorAffinityEx(PKAFFINITY_EX affinity, ULONG index)
{
    ULONG group = index_group(index);
    if (affinity->Size <= group)
        return FALSE;
    KAFFINITY bit = 1ull << index_bit(index);
    return (__atomic_fetch_or(&affinity->Bitmap[group], bit, __ATOMIC_SEQ_CST) & bit) != 0;
}

BOOLEAN NTAPI KeInterlockedClearProcessorAffinityEx(PKAFFINITY_EX affinity, ULONG index)
{
    ULONG group = index_group(index);
    if (affinity->Size <= group)
        return FALSE;
    KAFFINITY bit = 1ull << index_bit(index);
    return (__atomic_fetch_and(&affinity->Bitmap[group], ~bit, __ATOMIC_SEQ_CST) & bit) != 0;
}

void NTAPI KeAddGroupAffinityEx(PKAFFINITY_EX affinity, USHORT group, KAFFINITY mask)
{
    if (affinity->Count <= group) {
        if (affinity->Size <= group)
            return;
        affinity->Count = group + 1;
    }
    affinity->Bitmap[group] |= mask;
}

void NTAPI KeRemoveGroupAffinityEx(PKAFFINITY_EX affinity, USHORT group, KAFFINITY mask)
{
    if (affinity->Count > group)
        affinity->Bitmap[group] &= ~mask;
}

KAFFINITY NTAPI KeQueryGroupAffinityEx(PKAFFINITY_EX affinity, USHORT group)
{
    return group < affinity->Count ? affinity->Bitmap[group] : 0;
}

/* the group affinity of the set's group the other one names, ANDed with it; TRUE when not empty. */
BOOLEAN NTAPI KeAndGroupAffinityEx(PKAFFINITY_EX affinity, PKI_GROUP_AFFINITY group, PKI_GROUP_AFFINITY result)
{
    KI_GROUP_AFFINITY scratch;
    if (result) {
        memset(result->Reserved, 0, sizeof(result->Reserved));
        result->Group = group->Group;
    } else {
        result = &scratch;
    }
    result->Mask = group->Group < affinity->Count ? group->Mask & affinity->Bitmap[group->Group] : 0;
    return result->Mask != 0;
}

/* the first group with processors in it. */
NTSTATUS NTAPI KeFirstGroupAffinityEx(PKI_GROUP_AFFINITY result, PKAFFINITY_EX affinity)
{
    for (USHORT i = 0; i < affinity->Count; i++) {
        if (affinity->Bitmap[i]) {
            memset(result, 0, sizeof(*result));
            result->Group = i;
            result->Mask = affinity->Bitmap[i];
            return STATUS_SUCCESS;
        }
    }
    return STATUS_NO_MORE_ENTRIES_;
}

ULONG NTAPI KeCountSetBitsAffinityEx(PKAFFINITY_EX affinity)
{
    ULONG count = 0;
    for (USHORT i = 0; i < affinity->Count; i++)
        count += (ULONG)__builtin_popcountll(affinity->Bitmap[i]);
    return count;
}

BOOLEAN NTAPI KeIsEmptyAffinityEx(PKAFFINITY_EX affinity)
{
    for (USHORT i = 0; i < affinity->Count; i++)
        if (affinity->Bitmap[i])
            return FALSE;
    return TRUE;
}

/* the groups both use are the same, and the rest of the longer one is empty. */
BOOLEAN NTAPI KeIsEqualAffinityEx(PKAFFINITY_EX a, PKAFFINITY_EX b)
{
    const KAFFINITY_EX *longer = a->Count >= b->Count ? a : b;
    USHORT common = a->Count < b->Count ? a->Count : b->Count, i = 0;
    for (; i < common; i++)
        if (a->Bitmap[i] != b->Bitmap[i])
            return FALSE;
    for (; i < longer->Count; i++)
        if (longer->Bitmap[i])
            return FALSE;
    return TRUE;
}

/* every processor of a is in b. */
BOOLEAN NTAPI KeIsSubsetAffinityEx(PKAFFINITY_EX a, PKAFFINITY_EX b)
{
    USHORT common = a->Count < b->Count ? a->Count : b->Count, i = 0;
    for (; i < common; i++)
        if ((a->Bitmap[i] & b->Bitmap[i]) != a->Bitmap[i])
            return FALSE;
    for (; i < a->Count; i++)
        if (a->Bitmap[i])
            return FALSE;
    return TRUE;
}

/* TRUE when the processors are all in one group, which is told; a set with none is not. */
BOOLEAN NTAPI KeIsSingleGroupAffinityEx(PKAFFINITY_EX affinity, PUSHORT group)
{
    USHORT found = 0xffff;
    for (USHORT i = 0; i < affinity->Count; i++) {
        if (!affinity->Bitmap[i])
            continue;
        if (found != 0xffff) {
            if (group)
                *group = found;
            return FALSE;
        }
        found = i;
    }
    if (group)
        *group = found == 0xffff ? 32 : found;
    return found != 0xffff;
}

ULONG NTAPI KeFindFirstSetRightAffinityEx(PKAFFINITY_EX affinity)
{
    for (USHORT i = 0; i < affinity->Count; i++)
        if (affinity->Bitmap[i])
            return group_index(i, (ULONG)__builtin_ctzll(affinity->Bitmap[i]));
    return INVALID_PROCESSOR_INDEX;
}

ULONG NTAPI KeFindFirstSetLeftAffinityEx(PKAFFINITY_EX affinity)
{
    for (LONG i = (LONG)affinity->Count - 1; i >= 0; i--)
        if (affinity->Bitmap[i])
            return group_index((USHORT)i, 63 - (ULONG)__builtin_clzll(affinity->Bitmap[i]));
    return INVALID_PROCESSOR_INDEX;
}

/* the active processors: one group, the count of processors the answer. */
ULONG NTAPI KeQueryActiveProcessorAffinity(PKAFFINITY_EX affinity)
{
    KeInitializeAffinityEx(affinity);
    affinity->Bitmap[0] = active_mask();
    return KeNumberProcessors;
}

ULONG NTAPI KeQueryActiveProcessorAffinity2(PKAFFINITY_EX affinity)
{
    USHORT size = affinity->Size;
    affinity->Count = size ? 1 : 0;
    affinity->Reserved = 0;
    for (USHORT i = 0; i < size; i++)
        affinity->Bitmap[i] = i == 0 ? active_mask() : 0;
    return KeNumberProcessors;
}

/* ------------------------------------------------------------------ GROUP_AFFINITY */

void NTAPI KeProcessorGroupAffinity(PKI_GROUP_AFFINITY affinity, ULONG index)
{
    memset(affinity->Reserved, 0, sizeof(affinity->Reserved));
    affinity->Group = index_group(index);
    affinity->Mask = 1ull << index_bit(index);
}

BOOLEAN NTAPI KeCheckProcessorGroupAffinity(PKI_GROUP_AFFINITY affinity, ULONG index)
{
    return affinity->Group == index_group(index) && (affinity->Mask >> index_bit(index) & 1);
}

void NTAPI KeAddProcessorGroupAffinity(PKI_GROUP_AFFINITY affinity, ULONG index)
{
    if (affinity->Group == index_group(index))
        affinity->Mask |= 1ull << index_bit(index);
}

void NTAPI KeRemoveProcessorGroupAffinity(PKI_GROUP_AFFINITY affinity, ULONG index)
{
    if (affinity->Group == index_group(index))
        affinity->Mask &= ~(1ull << index_bit(index));
}

ULONG NTAPI KeCountSetBitsGroupAffinity(PKI_GROUP_AFFINITY affinity)
{
    return (ULONG)__builtin_popcountll(affinity->Mask);
}

ULONG NTAPI KeFindFirstSetRightGroupAffinity(PKI_GROUP_AFFINITY affinity)
{
    if (!affinity->Mask)
        return INVALID_PROCESSOR_INDEX;
    return group_index(affinity->Group, (ULONG)__builtin_ctzll(affinity->Mask));
}

ULONG NTAPI KeFindFirstSetLeftGroupAffinity(PKI_GROUP_AFFINITY affinity)
{
    if (!affinity->Mask)
        return INVALID_PROCESSOR_INDEX;
    return group_index(affinity->Group, 63 - (ULONG)__builtin_clzll(affinity->Mask));
}

/* ------------------------------------------------------------------ enumeration */

void NTAPI KeInitializeEnumerationContext(KI_ENUMERATION_CONTEXT *context, PKAFFINITY_EX affinity)
{
    context->Group = 0;
    context->Mask = affinity->Count ? affinity->Bitmap[0] : 0;
    context->Affinity = affinity;
}

void NTAPI KeInitializeEnumerationContextFromGroup(KI_ENUMERATION_CONTEXT *context, PKI_GROUP_AFFINITY affinity)
{
    context->Affinity = nullptr;
    context->Group = affinity->Group;
    context->Mask = affinity->Mask;
}

void NTAPI KeInitializeEnumerationContextFromAffinity(KI_ENUMERATION_CONTEXT *context, USHORT group, KAFFINITY mask)
{
    context->Affinity = nullptr;
    context->Group = group;
    context->Mask = mask;
}

/* the next processor of the context, lowest first, group after group of a whole set. */
NTSTATUS NTAPI KeEnumerateNextProcessor(PULONG index, KI_ENUMERATION_CONTEXT *context)
{
    ULONG groups = context->Affinity ? context->Affinity->Count : (ULONG)context->Group + 1;
    for (;;) {
        KAFFINITY mask = context->Mask;
        if (mask) {
            ULONG bit = (ULONG)__builtin_ctzll(mask);
            context->Mask = mask & ~(1ull << bit);
            *index = group_index(context->Group, bit);
            return STATUS_SUCCESS;
        }
        ULONG next = (ULONG)context->Group + 1;
        if (next >= groups)
            return STATUS_NO_MORE_ENTRIES_;
        context->Group = (USHORT)next;
        context->Mask = context->Affinity->Bitmap[next];
    }
}

/* ------------------------------------------------------------------ nodes and partitions */

/* one node, which holds the group: the affinities of its groups, STATUS_BUFFER_TOO_SMALL when they do not fit. */
NTSTATUS NTAPI KeQueryNodeActiveAffinity2(USHORT node, PKI_GROUP_AFFINITY affinities, USHORT count, PUSHORT required)
{
    if (node != 0)
        return STATUS_INVALID_PARAMETER;
    *required = 1;
    if (count < 1)
        return STATUS_BUFFER_TOO_SMALL;
    if (affinities) {
        memset(affinities, 0, sizeof(*affinities));
        affinities->Mask = active_mask();
    }
    return STATUS_SUCCESS;
}

USHORT NTAPI KeQueryNodeActiveProcessorCount(USHORT node)
{
    return node == 0 ? (USHORT)KeNumberProcessors : 0;
}

USHORT NTAPI KeQueryNodeMaximumProcessorCount(USHORT node)
{
    return node == 0 ? (USHORT)KeNumberProcessors : 0;
}

/* the system cpu partition holds every active processor. */
NTSTATUS NTAPI KeQuerySystemCpuPartitionAffinity(PKI_GROUP_AFFINITY affinities, USHORT count, PUSHORT returned)
{
    USHORT groups = active_mask() ? 1 : 0;
    if (count < groups) {
        *returned = groups;
        return STATUS_BUFFER_TOO_SMALL;
    }
    memset(affinities, 0, count * sizeof(*affinities));
    if (groups)
        affinities->Mask = active_mask();
    *returned = groups;
    return STATUS_SUCCESS;
}
