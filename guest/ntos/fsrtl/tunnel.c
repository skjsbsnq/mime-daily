#include "fsrtl.h"

/*
 * the tunnel cache keeps the short and long names and some data of a file that was deleted or renamed away, so that
 * one created in its place within fifteen seconds gets them back. entries are keyed by their directory and by one of
 * the names, the oldest first on the timer queue; 256 entries at most, as a workstation keeps. windows sorts them in a
 * splay tree as well, which a list of so few entries does without.
 */
#define TUNNEL_MAX_ENTRIES 256
#define TUNNEL_MAX_AGE (15 * 10000000LL)
#define TUNNEL_TAG KI_TAG('T', 'u', 'n', 'P')
#define TUNNEL_NAME_TAG KI_TAG('T', 'u', 'n', '4')
#define KEY_BY_SHORT_NAME 2
#define CASE_SENSITIVE 1

typedef struct {
    LIST_ENTRY Links;
    ULONG64 DirectoryKey;
    ULONG Flags;
    LONGLONG CreateTime;
    UNICODE_STRING ShortName, LongName;
    PVOID Data;
    ULONG DataLength;
} TUNNEL_NODE;

static PCUNICODE_STRING node_key(const TUNNEL_NODE *n)
{
    return n->Flags & KEY_BY_SHORT_NAME ? &n->ShortName : &n->LongName;
}

static BOOLEAN node_matches(const TUNNEL_NODE *n, ULONG64 key, PCUNICODE_STRING name, ULONG flags)
{
    if (n->DirectoryKey != key || RtlCompareUnicodeString(node_key(n), name, TRUE))
        return FALSE;
    return !(flags & CASE_SENSITIVE) || !RtlCompareUnicodeString(node_key(n), name, FALSE);
}

static void remove_node(PTUNNEL cache, TUNNEL_NODE *n)
{
    RemoveEntryList(&n->Links);
    cache->NumEntries--;
    ExFreePoolWithTag(n, TUNNEL_TAG);
}

/* entries past their age go, then the oldest while there are too many. */
static void prune(PTUNNEL cache)
{
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    while (!IsListEmpty(&cache->TimerQueue)) {
        TUNNEL_NODE *n = CONTAINING_RECORD(cache->TimerQueue.Flink, TUNNEL_NODE, Links);
        if (n->CreateTime >= now.QuadPart - TUNNEL_MAX_AGE && n->CreateTime <= now.QuadPart &&
            cache->NumEntries <= TUNNEL_MAX_ENTRIES)
            break;
        remove_node(cache, n);
    }
}

void NTAPI FsRtlInitializeTunnelCache(PTUNNEL cache)
{
    ExInitializeFastMutex(&cache->Mutex);
    cache->Cache = nullptr;
    InitializeListHead(&cache->TimerQueue);
    cache->NumEntries = 0;
}

void NTAPI FsRtlDeleteTunnelCache(PTUNNEL cache)
{
    while (!IsListEmpty(&cache->TimerQueue))
        remove_node(cache, CONTAINING_RECORD(cache->TimerQueue.Flink, TUNNEL_NODE, Links));
    cache->Cache = nullptr;
}

/* the names and data of a file leaving a directory; an entry under the same key is replaced. */
void NTAPI FsRtlAddToTunnelCacheEx(PTUNNEL cache, ULONG64 key, PUNICODE_STRING short_name, PUNICODE_STRING long_name,
                                   ULONG flags, ULONG length, PVOID data)
{
    SIZE_T size = sizeof(TUNNEL_NODE) + short_name->Length + long_name->Length + length;
    TUNNEL_NODE *n = ExAllocatePool2(POOL_FLAG_PAGED, size, TUNNEL_TAG);
    if (!n)
        return;
    n->DirectoryKey = key;
    n->Flags = flags & KEY_BY_SHORT_NAME;
    PUCHAR at = (PUCHAR)(n + 1);
    n->ShortName = (UNICODE_STRING){short_name->Length, short_name->Length, (PWSTR)at};
    memcpy(at, short_name->Buffer, short_name->Length);
    at += short_name->Length;
    n->LongName = (UNICODE_STRING){long_name->Length, long_name->Length, (PWSTR)at};
    memcpy(at, long_name->Buffer, long_name->Length);
    at += long_name->Length;
    n->Data = at;
    n->DataLength = length;
    memcpy(at, data, length);
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    n->CreateTime = now.QuadPart;
    ExAcquireFastMutex(&cache->Mutex);
    for (PLIST_ENTRY e = cache->TimerQueue.Flink; e != &cache->TimerQueue; e = e->Flink) {
        TUNNEL_NODE *old = CONTAINING_RECORD(e, TUNNEL_NODE, Links);
        if (node_matches(old, key, node_key(n), flags)) {
            remove_node(cache, old);
            break;
        }
    }
    InsertTailList(&cache->TimerQueue, &n->Links);
    cache->NumEntries++;
    prune(cache);
    ExReleaseFastMutex(&cache->Mutex);
}

void NTAPI FsRtlAddToTunnelCache(PTUNNEL cache, ULONG64 key, PUNICODE_STRING short_name, PUNICODE_STRING long_name,
                                 BOOLEAN key_by_short_name, ULONG length, PVOID data)
{
    FsRtlAddToTunnelCacheEx(cache, key, short_name, long_name, key_by_short_name ? KEY_BY_SHORT_NAME : 0, length,
                            data);
}

/*
 * the names and data a file created under the name gets back. the long name grows into paged pool when it does not
 * fit the caller's buffer, which the caller frees.
 */
BOOLEAN NTAPI FsRtlFindInTunnelCacheEx(PTUNNEL cache, ULONG64 key, PUNICODE_STRING name, PUNICODE_STRING short_name,
                                       PUNICODE_STRING long_name, ULONG flags, PULONG length, PVOID data)
{
    BOOLEAN found = FALSE;
    ExAcquireFastMutex(&cache->Mutex);
    prune(cache);
    for (PLIST_ENTRY e = cache->TimerQueue.Flink; e != &cache->TimerQueue; e = e->Flink) {
        TUNNEL_NODE *n = CONTAINING_RECORD(e, TUNNEL_NODE, Links);
        if (!node_matches(n, key, name, flags))
            continue;
        if (*length < n->DataLength || (n->DataLength && !data)) {
            *length = n->DataLength;
            break;
        }
        RtlCopyUnicodeString(short_name, &n->ShortName);
        if (long_name->MaximumLength < n->LongName.Length) {
            PWSTR grown = ExAllocatePool2(POOL_FLAG_PAGED, n->LongName.Length, TUNNEL_NAME_TAG);
            if (!grown) {
                ExReleaseFastMutex(&cache->Mutex);
                ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
            }
            long_name->Buffer = grown;
            long_name->MaximumLength = long_name->Length = n->LongName.Length;
            memcpy(grown, n->LongName.Buffer, n->LongName.Length);
        } else {
            RtlCopyUnicodeString(long_name, &n->LongName);
        }
        if (n->DataLength)
            memcpy(data, n->Data, n->DataLength);
        *length = n->DataLength;
        found = TRUE;
        break;
    }
    ExReleaseFastMutex(&cache->Mutex);
    return found;
}

BOOLEAN NTAPI FsRtlFindInTunnelCache(PTUNNEL cache, ULONG64 key, PUNICODE_STRING name, PUNICODE_STRING short_name,
                                     PUNICODE_STRING long_name, PULONG length, PVOID data)
{
    return FsRtlFindInTunnelCacheEx(cache, key, name, short_name, long_name, 0, length, data);
}

/* every entry of a directory, when the directory itself goes. */
void NTAPI FsRtlDeleteKeyFromTunnelCache(PTUNNEL cache, ULONG64 key)
{
    ExAcquireFastMutex(&cache->Mutex);
    for (PLIST_ENTRY e = cache->TimerQueue.Flink; e != &cache->TimerQueue;) {
        TUNNEL_NODE *n = CONTAINING_RECORD(e, TUNNEL_NODE, Links);
        e = e->Flink;
        if (n->DirectoryKey == key)
            remove_node(cache, n);
    }
    ExReleaseFastMutex(&cache->Mutex);
}
