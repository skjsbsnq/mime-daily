#include "../ntos.h"
#include <mime/rtltables.h>

/*
 * dynamic hash tables: linear hashing over buckets of entries sorted by signature. TableSize buckets are in use; the
 * ones below Pivot were split in this round and take one more bit of the hash. up to 128 buckets the directory is the
 * bucket array; past that it holds 16 arrays, the first of 128 buckets and each next one twice the size before it.
 * weak enumerators sit in the chains as entries of signature 0.
 */

#define FAST_FAIL_CORRUPT_LIST_ENTRY 3
#define HASH_TABLE_TAG 0x62615448 /* HTab. */
#define HASH_TABLE_MAX_SIZE 0x7FFF80
#define HASH_DIRECTORY_SIZE 0x80

static ULONG bit_index(ULONG value)
{
    return 31 - __builtin_clz(value);
}

static PRTL_DYNAMIC_HASH_TABLE_ENTRY hash_entry(PLIST_ENTRY link)
{
    return CONTAINING_RECORD(link, RTL_DYNAMIC_HASH_TABLE_ENTRY, Linkage);
}

static ULONG hash_value(PRTL_DYNAMIC_HASH_TABLE table, ULONG_PTR signature)
{
    ULONG h = (ULONG)signature >> (table->Shift & 31);
    return ((69069 * h + 1) & 0xFFFF0000) | ((1103515245 * h + 12345) >> 16);
}

static ULONG bucket_of(PRTL_DYNAMIC_HASH_TABLE table, ULONG_PTR signature)
{
    ULONG value = hash_value(table, signature), bucket = value & table->DivisorMask;
    if (bucket < table->Pivot)
        bucket = value & ((table->DivisorMask << 1) | 1);
    return bucket;
}

static PLIST_ENTRY chain_head(PRTL_DYNAMIC_HASH_TABLE table, ULONG bucket)
{
    PLIST_ENTRY buckets = table->Directory;
    if (table->TableSize > 128) {
        ULONG level = bit_index(bucket + 128);
        bucket = (bucket + 128) ^ (1u << level);
        buckets = ((PLIST_ENTRY *)table->Directory)[level - 7];
    }
    return &buckets[bucket];
}

static PLIST_ENTRY allocate_buckets(ULONG level)
{
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(LIST_ENTRY) << (level + 7), HASH_TABLE_TAG);
}

static void insert_after(PLIST_ENTRY previous, PLIST_ENTRY entry)
{
    PLIST_ENTRY next = previous->Flink;
    if (next->Blink != previous)
        __fastfail(FAST_FAIL_CORRUPT_LIST_ENTRY);
    entry->Flink = next;
    entry->Blink = previous;
    next->Blink = entry;
    previous->Flink = entry;
}

static void unlink_entry(PLIST_ENTRY entry)
{
    PLIST_ENTRY next = entry->Flink, previous = entry->Blink;
    if (next->Blink != entry || previous->Flink != entry)
        __fastfail(FAST_FAIL_CORRUPT_LIST_ENTRY);
    previous->Flink = next;
    next->Blink = previous;
}

/* the chain of signature and the link the entry would follow: entries of signature 0 are passed over. */
static void populate_context(PRTL_DYNAMIC_HASH_TABLE table, PRTL_DYNAMIC_HASH_TABLE_CONTEXT context,
                             ULONG_PTR signature)
{
    PLIST_ENTRY head = chain_head(table, bucket_of(table, signature)), previous = head;
    for (PLIST_ENTRY link = head->Flink; link != head; link = link->Flink) {
        ULONG_PTR other = hash_entry(link)->Signature;
        if (other && other >= signature)
            break;
        previous = link;
    }
    context->ChainHead = head;
    context->PrevLinkage = previous;
    context->Signature = signature;
}

void NTAPI RtlDeleteHashTable(PRTL_DYNAMIC_HASH_TABLE table)
{
    PVOID directory = table->Directory;
    if (directory) {
        if (table->TableSize > 128) {
            PVOID *levels = directory;
            for (ULONG level = 0; level < 16 && levels[level]; level++)
                ExFreePoolWithTag(levels[level], 0);
        }
        ExFreePoolWithTag(directory, 0);
    }
    if (table->Flags & RTL_HASH_ALLOCATED_HEADER)
        ExFreePoolWithTag(table, 0);
}

/* the size is a power of two from 128 up; a table the caller did not bring is allocated and freed with it. */
BOOLEAN NTAPI RtlCreateHashTableEx(PRTL_DYNAMIC_HASH_TABLE *out, ULONG size, ULONG shift, ULONG flags)
{
    if ((size & (size - 1)) || size - 128 > HASH_TABLE_MAX_SIZE - 128)
        return FALSE;
    PRTL_DYNAMIC_HASH_TABLE table = *out;
    ULONG allocated = 0;
    if (!table) {
        table = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*table), HASH_TABLE_TAG);
        if (!table)
            return FALSE;
        allocated = RTL_HASH_ALLOCATED_HEADER;
    }
    table->NumEntries = 0;
    table->NonEmptyBuckets = 0;
    table->NumEnumerators = 0;
    table->Directory = nullptr;
    table->Pivot = 0;
    table->Flags = (flags & ~RTL_HASH_ALLOCATED_HEADER) | allocated;
    table->TableSize = size;
    table->DivisorMask = size - 1;
    table->Shift = shift;
    if (size > 128) {
        ULONG top = bit_index(size + 127), last = top - 7, tail = (size + 127) ^ (1u << top);
        PLIST_ENTRY *levels = ExAllocatePool2(POOL_FLAG_NON_PAGED, HASH_DIRECTORY_SIZE, HASH_TABLE_TAG);
        if (!levels)
            goto fail;
        memset(levels, 0, HASH_DIRECTORY_SIZE);
        table->Directory = levels;
        for (ULONG level = 0; level <= last; level++) {
            PLIST_ENTRY buckets = allocate_buckets(level);
            if (!buckets)
                goto fail;
            ULONG count = level < last ? 1u << (level + 7) : tail + 1;
            for (ULONG i = 0; i < count; i++)
                InitializeListHead(&buckets[i]);
            levels[level] = buckets;
        }
    } else {
        PLIST_ENTRY buckets = allocate_buckets(0);
        if (!buckets)
            goto fail;
        for (ULONG i = 0; i < size; i++)
            InitializeListHead(&buckets[i]);
        table->Directory = buckets;
    }
    *out = table;
    return TRUE;
fail:
    RtlDeleteHashTable(table);
    return FALSE;
}

BOOLEAN NTAPI RtlCreateHashTable(PRTL_DYNAMIC_HASH_TABLE *out, ULONG shift, ULONG flags)
{
    return RtlCreateHashTableEx(out, 128, shift, flags);
}

/* a context a lookup filled in places the entry without searching the chain again. */
BOOLEAN NTAPI RtlInsertEntryHashTable(PRTL_DYNAMIC_HASH_TABLE table, PRTL_DYNAMIC_HASH_TABLE_ENTRY entry,
                                      ULONG_PTR signature, PRTL_DYNAMIC_HASH_TABLE_CONTEXT context)
{
    if (!signature)
        return FALSE;
    RTL_DYNAMIC_HASH_TABLE_CONTEXT local;
    entry->Signature = signature;
    table->NumEntries++;
    if (!context) {
        context = &local;
        populate_context(table, context, signature);
    } else if (!context->ChainHead) {
        populate_context(table, context, signature);
    }
    if (IsListEmpty(context->ChainHead))
        table->NonEmptyBuckets++;
    insert_after(context->PrevLinkage, &entry->Linkage);
    return TRUE;
}

BOOLEAN NTAPI RtlRemoveEntryHashTable(PRTL_DYNAMIC_HASH_TABLE table, PRTL_DYNAMIC_HASH_TABLE_ENTRY entry,
                                      PRTL_DYNAMIC_HASH_TABLE_CONTEXT context)
{
    ULONG_PTR signature = entry->Signature;
    table->NumEntries--;
    if (entry->Linkage.Flink == entry->Linkage.Blink)
        table->NonEmptyBuckets--;
    unlink_entry(&entry->Linkage);
    if (context && !context->ChainHead)
        populate_context(table, context, signature);
    return TRUE;
}

PRTL_DYNAMIC_HASH_TABLE_ENTRY NTAPI RtlLookupEntryHashTable(PRTL_DYNAMIC_HASH_TABLE table, ULONG_PTR signature,
                                                            PRTL_DYNAMIC_HASH_TABLE_CONTEXT context)
{
    RTL_DYNAMIC_HASH_TABLE_CONTEXT local;
    if (!context)
        context = &local;
    populate_context(table, context, signature);
    PLIST_ENTRY next = context->PrevLinkage->Flink;
    if (next == context->ChainHead || hash_entry(next)->Signature != signature)
        return nullptr;
    return hash_entry(next);
}

/* the next entry of the signature the context was filled in for, past the weak enumerators in the chain. */
PRTL_DYNAMIC_HASH_TABLE_ENTRY NTAPI RtlGetNextEntryHashTable(PRTL_DYNAMIC_HASH_TABLE table,
                                                             PRTL_DYNAMIC_HASH_TABLE_CONTEXT context)
{
    PLIST_ENTRY current = context->PrevLinkage->Flink, next = current->Flink;
    if (next == context->ChainHead)
        return nullptr;
    if (table->NumEnumerators) {
        for (PLIST_ENTRY link = next; link != context->ChainHead; link = link->Flink) {
            next = link;
            if (hash_entry(link)->Signature)
                break;
            current = link;
        }
    }
    if (hash_entry(next)->Signature != context->Signature)
        return nullptr;
    context->PrevLinkage = current;
    return hash_entry(next);
}

BOOLEAN NTAPI RtlInitWeakEnumerationHashTable(PRTL_DYNAMIC_HASH_TABLE table,
                                              PRTL_DYNAMIC_HASH_TABLE_ENUMERATOR enumerator)
{
    PLIST_ENTRY head = chain_head(table, 0);
    table->NumEnumerators++;
    if (IsListEmpty(head))
        table->NonEmptyBuckets++;
    insert_after(head, &enumerator->HashEntry.Linkage);
    enumerator->BucketIndex = 0;
    enumerator->HashEntry.Signature = 0;
    enumerator->ChainHead = head;
    return TRUE;
}

BOOLEAN NTAPI RtlInitEnumerationHashTable(PRTL_DYNAMIC_HASH_TABLE table, PRTL_DYNAMIC_HASH_TABLE_ENUMERATOR enumerator)
{
    return RtlInitWeakEnumerationHashTable(table, enumerator);
}

/* the enumerator moves along behind each entry it returns, so entries inserted or removed meanwhile do not lose it. */
PRTL_DYNAMIC_HASH_TABLE_ENTRY NTAPI RtlWeaklyEnumerateEntryHashTable(PRTL_DYNAMIC_HASH_TABLE table,
                                                                     PRTL_DYNAMIC_HASH_TABLE_ENUMERATOR enumerator)
{
    ULONG size = table->TableSize;
    for (ULONG bucket = enumerator->BucketIndex; bucket < size; bucket++) {
        PLIST_ENTRY head, link;
        if (bucket == enumerator->BucketIndex) {
            head = enumerator->ChainHead;
            link = &enumerator->HashEntry.Linkage;
        } else {
            head = chain_head(table, bucket);
            link = head;
        }
        for (link = link->Flink; link != head; link = link->Flink) {
            if (!hash_entry(link)->Signature)
                continue;
            unlink_entry(&enumerator->HashEntry.Linkage);
            PLIST_ENTRY old = enumerator->ChainHead;
            if (old != head) {
                if (IsListEmpty(old))
                    table->NonEmptyBuckets--;
                if (IsListEmpty(head))
                    table->NonEmptyBuckets++;
            }
            enumerator->BucketIndex = bucket;
            enumerator->ChainHead = head;
            insert_after(link, &enumerator->HashEntry.Linkage);
            return hash_entry(link);
        }
    }
    return nullptr;
}

PRTL_DYNAMIC_HASH_TABLE_ENTRY NTAPI RtlEnumerateEntryHashTable(PRTL_DYNAMIC_HASH_TABLE table,
                                                               PRTL_DYNAMIC_HASH_TABLE_ENUMERATOR enumerator)
{
    return RtlWeaklyEnumerateEntryHashTable(table, enumerator);
}

void NTAPI RtlEndWeakEnumerationHashTable(PRTL_DYNAMIC_HASH_TABLE table, PRTL_DYNAMIC_HASH_TABLE_ENUMERATOR enumerator)
{
    table->NumEnumerators--;
    if (enumerator->HashEntry.Linkage.Flink != &enumerator->HashEntry.Linkage) {
        unlink_entry(&enumerator->HashEntry.Linkage);
        if (IsListEmpty(enumerator->ChainHead))
            table->NonEmptyBuckets--;
    }
    enumerator->ChainHead = nullptr;
}

void NTAPI RtlEndEnumerationHashTable(PRTL_DYNAMIC_HASH_TABLE table, PRTL_DYNAMIC_HASH_TABLE_ENUMERATOR enumerator)
{
    RtlEndWeakEnumerationHashTable(table, enumerator);
}

/* a strong enumerator stays out of the chains: CurEntry is the entry returned last, the table must not change. */
BOOLEAN NTAPI RtlInitStrongEnumerationHashTable(PRTL_DYNAMIC_HASH_TABLE table,
                                                PRTL_DYNAMIC_HASH_TABLE_ENUMERATOR enumerator)
{
    RTL_DYNAMIC_HASH_TABLE_CONTEXT context;
    populate_context(table, &context, 0);
    memset(enumerator, 0, sizeof(*enumerator));
    enumerator->CurEntry = context.ChainHead;
    enumerator->ChainHead = context.ChainHead;
    return TRUE;
}

PRTL_DYNAMIC_HASH_TABLE_ENTRY NTAPI RtlStronglyEnumerateEntryHashTable(PRTL_DYNAMIC_HASH_TABLE table,
                                                                       PRTL_DYNAMIC_HASH_TABLE_ENUMERATOR enumerator)
{
    for (ULONG bucket = enumerator->BucketIndex; bucket < table->TableSize; bucket++) {
        PLIST_ENTRY head, link;
        if (bucket == enumerator->BucketIndex) {
            link = enumerator->CurEntry;
            head = enumerator->ChainHead;
        } else {
            head = chain_head(table, bucket);
            link = head;
        }
        for (link = link->Flink; link != head; link = link->Flink) {
            if (hash_entry(link)->Signature) {
                enumerator->BucketIndex = bucket;
                enumerator->ChainHead = head;
                enumerator->CurEntry = link;
                return hash_entry(link);
            }
        }
    }
    return nullptr;
}

void NTAPI RtlEndStrongEnumerationHashTable(PRTL_DYNAMIC_HASH_TABLE table,
                                            PRTL_DYNAMIC_HASH_TABLE_ENUMERATOR enumerator)
{
}

/* splits the bucket at Pivot into a new last bucket; tables with weak enumerators do not change size. */
BOOLEAN NTAPI RtlExpandHashTable(PRTL_DYNAMIC_HASH_TABLE table)
{
    ULONG size = table->TableSize;
    if (size == HASH_TABLE_MAX_SIZE || table->NumEnumerators)
        return FALSE;
    ULONG level = bit_index(size + 128) - 7, slot = (size + 128) ^ (1u << (level + 7));
    if (size == 128) {
        PVOID *levels = ExAllocatePool2(POOL_FLAG_NON_PAGED, HASH_DIRECTORY_SIZE, HASH_TABLE_TAG);
        if (!levels)
            return FALSE;
        memset(levels, 0, HASH_DIRECTORY_SIZE);
        levels[0] = table->Directory;
        table->Directory = levels;
    }
    PLIST_ENTRY *levels = table->Directory;
    if (!levels[level]) {
        levels[level] = allocate_buckets(level);
        if (!levels[level]) {
            if (table->TableSize == 128) {
                table->Directory = levels[0];
                ExFreePoolWithTag(levels, 0);
            }
            return FALSE;
        }
    }
    table->TableSize++;
    PLIST_ENTRY source = chain_head(table, table->Pivot);
    table->Pivot++;
    PLIST_ENTRY target = &levels[level][slot];
    InitializeListHead(target);
    if (!IsListEmpty(source)) {
        ULONG mask = (table->DivisorMask << 1) | 1;
        PLIST_ENTRY previous = source;
        do {
            PLIST_ENTRY link = previous->Flink;
            if ((hash_value(table, hash_entry(link)->Signature) & mask) == table->TableSize - 1) {
                unlink_entry(link);
                insert_after(target->Blink, link);
            } else {
                previous = link;
            }
        } while (previous->Flink != source);
        if (!IsListEmpty(target))
            table->NonEmptyBuckets++;
        if (IsListEmpty(source))
            table->NonEmptyBuckets--;
    }
    if (table->Pivot == table->DivisorMask + 1) {
        table->Pivot = 0;
        table->DivisorMask = (table->DivisorMask << 1) | 1;
    }
    return TRUE;
}

/* merges the last bucket back into the one it was split from, keeping that chain sorted by signature. */
BOOLEAN NTAPI RtlContractHashTable(PRTL_DYNAMIC_HASH_TABLE table)
{
    ULONG size = table->TableSize;
    if (size == 128 || table->NumEnumerators)
        return FALSE;
    if (table->Pivot) {
        table->Pivot--;
    } else {
        table->DivisorMask >>= 1;
        table->Pivot = table->DivisorMask;
    }
    PLIST_ENTRY source = chain_head(table, size - 1), target = chain_head(table, table->Pivot);
    table->TableSize--;
    if (!IsListEmpty(source) && !IsListEmpty(target))
        table->NonEmptyBuckets--;
    PLIST_ENTRY at = target;
    while (!IsListEmpty(source)) {
        PLIST_ENTRY link = source->Flink;
        if (link->Blink != source || link->Flink->Blink != link)
            __fastfail(FAST_FAIL_CORRUPT_LIST_ENTRY);
        source->Flink = link->Flink;
        link->Flink->Blink = source;
        for (PLIST_ENTRY next = at->Flink; next != target; next = next->Flink) {
            if (hash_entry(next)->Signature >= hash_entry(link)->Signature)
                break;
            at = next;
        }
        insert_after(at, link);
    }
    ULONG total = table->TableSize + 128, level = bit_index(total);
    if ((1u << level) == total) {
        PVOID *levels = table->Directory;
        ExFreePoolWithTag(levels[level - 7], 0);
        levels[level - 7] = nullptr;
        if (table->TableSize == 128) {
            table->Directory = levels[0];
            ExFreePoolWithTag(levels, 0);
        }
    }
    return TRUE;
}
