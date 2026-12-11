#include <mime/ddk.h>

/* a container in the high half, below it the offset of a block in sectors of 512 bytes and the record in that block. */
typedef struct _CLFS_LSN {
    ULONGLONG Value;
} CLFS_LSN, *PCLFS_LSN;

#define LSN_INVALID 0xFFFFFFFF00000000ull
#define LSN_RECORD_MASK 0x1FFu
#define LSN_BLOCK_MASK 0xFFFFFE00u

const CLFS_LSN CLFS_LSN_INVALID = {LSN_INVALID};
const CLFS_LSN CLFS_LSN_NULL = {0};

CLFS_LSN NTAPI ClfsLsnCreate(ULONG container, ULONG block, ULONG record)
{
    CLFS_LSN lsn = {LSN_INVALID};
    if (container != 0xFFFFFFFF && !(block & LSN_RECORD_MASK) && !(record & LSN_BLOCK_MASK))
        lsn.Value = record | block | ((ULONGLONG)container << 32);
    return lsn;
}

ULONG NTAPI ClfsLsnContainer(const CLFS_LSN *lsn)
{
    return lsn ? (ULONG)(lsn->Value >> 32) : 0xFFFFFFFF;
}

ULONG NTAPI ClfsLsnBlockOffset(const CLFS_LSN *lsn)
{
    return lsn ? (ULONG)lsn->Value & LSN_BLOCK_MASK : 0xFFFFFFFF;
}

ULONG NTAPI ClfsLsnRecordSequence(const CLFS_LSN *lsn)
{
    return lsn ? (ULONG)lsn->Value & LSN_RECORD_MASK : 0xFFFFFFFF;
}

BOOLEAN NTAPI ClfsLsnNull(const CLFS_LSN *lsn)
{
    return lsn && lsn->Value == 0;
}

BOOLEAN NTAPI ClfsLsnInvalid(const CLFS_LSN *lsn)
{
    return lsn && lsn->Value == LSN_INVALID;
}

BOOLEAN NTAPI ClfsLsnEqual(const CLFS_LSN *a, const CLFS_LSN *b)
{
    return a && b && a->Value == b->Value;
}

BOOLEAN NTAPI ClfsLsnLess(const CLFS_LSN *a, const CLFS_LSN *b)
{
    return a && b && a->Value < b->Value;
}

BOOLEAN NTAPI ClfsLsnGreater(const CLFS_LSN *a, const CLFS_LSN *b)
{
    return a && b && a->Value > b->Value;
}

/* the bytes between the blocks of two records, plus one block: zero only for one and the same record. */
NTSTATUS NTAPI ClfsLsnDifference(PCLFS_LSN start, PCLFS_LSN finish, ULONG container_size, ULONG max_block,
                                 PLONGLONG difference)
{
    if (!start || !finish || !difference || !max_block || !container_size)
        return STATUS_INVALID_PARAMETER;
    *difference = 0;
    if (start->Value == finish->Value)
        return STATUS_SUCCESS;
    ULONGLONG from = ((start->Value & LSN_BLOCK_MASK) + (start->Value >> 32) * container_size);
    ULONGLONG to = ((finish->Value & LSN_BLOCK_MASK) + (finish->Value >> 32) * container_size);
    ULONGLONG distance = to > from ? to - from : from - to;
    if (distance > 0x7fffffffffffffffull - max_block)
        return STATUS_INTEGER_OVERFLOW;
    *difference = (LONGLONG)(distance + max_block);
    return STATUS_SUCCESS;
}

