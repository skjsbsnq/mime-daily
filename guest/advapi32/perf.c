/*
 * version 2 performance counter providers, PerfStartProviderEx and friends. a provider writes counters to memory that
 * consumers read through the performance data helper, which does not exist here. the calls accept what a provider
 * does and return their own blocks so it runs, but the counters are never published.
 */
#include "advapi32_private.h"

#define PERF_MAX_COUNTERS 64

/* what a provider says about a counter set: the id and size of each counter, in the order it gave them. */
typedef struct PERF_SET {
    struct PERF_SET *Next;
    GUID Id;
    ULONG Count;
    ULONG CounterIds[PERF_MAX_COUNTERS];
    ULONG CounterSizes[PERF_MAX_COUNTERS];
} PERF_SET;

typedef struct PERF_PROVIDER {
    struct PERF_PROVIDER *Next;
    GUID Id;
    PERF_SET *Sets;
} PERF_PROVIDER;

/* the header of a counter set in the template a provider hands over, followed by one counter record each. */
typedef struct PERF_SET_HEADER {
    GUID CounterSetGuid;
    GUID ProviderGuid;
    ULONG NumCounters;
    ULONG InstanceType;
} PERF_SET_HEADER;

typedef struct PERF_COUNTER_RECORD {
    ULONG CounterId;
    ULONG Type;
    ULONGLONG Attrib;
    ULONG Size;
    ULONG DetailLevel;
    LONG Scale;
    ULONG Offset;
} PERF_COUNTER_RECORD;

/* an instance block header: counter set, id and name, with room for the counter values. */
typedef struct PERF_INSTANCE {
    GUID CounterSet;
    ULONG InstanceId;
    ULONG InstanceNameOffset;
    ULONG InstanceNameSize;
    ULONG Reserved;
    PVOID Counters[PERF_MAX_COUNTERS];
    ULONG Count;
    ULONG CounterIds[PERF_MAX_COUNTERS];
    ULONG CounterSizes[PERF_MAX_COUNTERS];
    volatile ULONGLONG Values[PERF_MAX_COUNTERS];
    struct PERF_INSTANCE *Next;
    WCHAR Name[128];
#ifdef __i386__
    HANDLE Provider;
#endif
} PERF_INSTANCE;

static SRWLOCK g_perf_lock = SRWLOCK_INIT;
static PERF_PROVIDER *g_providers;
static PERF_INSTANCE *g_perf_instances;

/* the started provider the handle names, or NULL. the caller holds the lock. */
static PERF_PROVIDER *provider_of(HANDLE handle)
{
    for (PERF_PROVIDER *p = g_providers; p; p = p->Next)
        if (p == handle)
            return p;
    return nullptr;
}

ADVAPI ULONG WINAPI PerfStartProviderEx(PGUID id, PVOID context, HANDLE *handle)
{
    if (!id || !handle)
        return ERROR_INVALID_PARAMETER;
    PERF_PROVIDER *provider = LocalAlloc(LPTR, sizeof(*provider));
    if (!provider)
        return ERROR_NOT_ENOUGH_MEMORY;
    provider->Id = *id;
    AcquireSRWLockExclusive(&g_perf_lock);
    provider->Next = g_providers;
    g_providers = provider;
    ReleaseSRWLockExclusive(&g_perf_lock);
    *handle = provider;
    return ERROR_SUCCESS;
}

#ifdef __i386__
/* The local provider has no consumer to issue control callbacks. */
ADVAPI ULONG WINAPI PerfStartProvider(PGUID id, PVOID callback, HANDLE *handle)
{
    return PerfStartProviderEx(id, nullptr, handle);
}
#endif

ADVAPI ULONG WINAPI PerfStopProvider(HANDLE handle)
{
    AcquireSRWLockExclusive(&g_perf_lock);
    PERF_PROVIDER **link = &g_providers;
    while (*link && *link != handle)
        link = &(*link)->Next;
    PERF_PROVIDER *provider = *link;
    if (provider) {
        *link = provider->Next;
#ifdef __i386__
        /* A later provider may reuse this handle. */
        for (PERF_INSTANCE *instance = g_perf_instances; instance; instance = instance->Next)
            if (instance->Provider == handle)
                instance->Provider = nullptr;
#endif
    }
    ReleaseSRWLockExclusive(&g_perf_lock);
    if (!provider)
        return ERROR_INVALID_HANDLE;
    while (provider->Sets) {
        PERF_SET *set = provider->Sets;
        provider->Sets = set->Next;
        LocalFree(set);
    }
    LocalFree(provider);
    return ERROR_SUCCESS;
}

static BOOL started(HANDLE handle)
{
    AcquireSRWLockShared(&g_perf_lock);
    BOOL found = provider_of(handle) != nullptr;
    ReleaseSRWLockShared(&g_perf_lock);
    return found;
}

ADVAPI ULONG WINAPI PerfSetCounterSetInfo(HANDLE handle, PVOID counter_set, ULONG size)
{
    if (!started(handle))
        return ERROR_INVALID_HANDLE;
    if (!counter_set || size < sizeof(PERF_SET_HEADER))
        return ERROR_INVALID_PARAMETER;
    const PERF_SET_HEADER *header = counter_set;
    if (header->NumCounters > PERF_MAX_COUNTERS ||
        size < sizeof(*header) + (SIZE_T)header->NumCounters * sizeof(PERF_COUNTER_RECORD))
        return ERROR_INVALID_PARAMETER;
    PERF_SET *set = LocalAlloc(LPTR, sizeof(*set));
    if (!set)
        return ERROR_NOT_ENOUGH_MEMORY;
    set->Id = header->CounterSetGuid;
    set->Count = header->NumCounters;
    const PERF_COUNTER_RECORD *records = (const PERF_COUNTER_RECORD *)(header + 1);
    for (ULONG i = 0; i < set->Count; i++) {
        set->CounterIds[i] = records[i].CounterId;
        set->CounterSizes[i] = records[i].Size;
    }
    AcquireSRWLockExclusive(&g_perf_lock);
    PERF_PROVIDER *provider = provider_of(handle);
    if (provider) {
        set->Next = provider->Sets;
        provider->Sets = set;
    }
    ReleaseSRWLockExclusive(&g_perf_lock);
    if (!provider)
        LocalFree(set);
    return provider ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

ADVAPI PVOID WINAPI PerfCreateInstance(HANDLE handle, const GUID *counter_set, PCWSTR name, ULONG id)
{
    if (!started(handle) || !counter_set || !name) {
        SetLastError(started(handle) ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
        return nullptr;
    }
    PERF_INSTANCE *instance = LocalAlloc(LPTR, sizeof(*instance));
    if (!instance) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    instance->CounterSet = *counter_set;
    instance->InstanceId = id;
    SIZE_T name_len = wcslen(name);
    if (name_len >= RTL_NUMBER_OF(instance->Name)) {
      name_len = RTL_NUMBER_OF(instance->Name) - 1;
    }
    memcpy(instance->Name, name, name_len * sizeof(WCHAR));
    instance->Name[name_len] = 0;
    instance->InstanceNameSize = (ULONG)((name_len + 1) * sizeof(WCHAR));
    AcquireSRWLockExclusive(&g_perf_lock);
    PERF_PROVIDER *provider = provider_of(handle);
#ifdef __i386__
    instance->Provider = provider;
#endif
    for (PERF_SET *set = provider ? provider->Sets : nullptr; set; set = set->Next) {
        if (memcmp(&set->Id, counter_set, sizeof(GUID)) != 0)
            continue;
        instance->Count = set->Count;
        memcpy(instance->CounterIds, set->CounterIds, sizeof(set->CounterIds));
        memcpy(instance->CounterSizes, set->CounterSizes, sizeof(set->CounterSizes));
        break;
    }
    instance->Next = g_perf_instances;
    g_perf_instances = instance;
    ReleaseSRWLockExclusive(&g_perf_lock);
    SetLastError(ERROR_SUCCESS);
    return instance;
}

#ifdef __i386__
ADVAPI PVOID WINAPI PerfQueryInstance(HANDLE handle, const GUID *counter_set, PCWSTR name, ULONG id)
{
    if (!counter_set || !name) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    AcquireSRWLockShared(&g_perf_lock);
    PERF_INSTANCE *found = nullptr;
    DWORD error = ERROR_INVALID_HANDLE;
    if (provider_of(handle)) {
        error = ERROR_NOT_FOUND;
        for (PERF_INSTANCE *p = g_perf_instances; p; p = p->Next) {
            if (p->Provider == handle && p->InstanceId == id && !memcmp(&p->CounterSet, counter_set, sizeof(GUID)) &&
                !wcscmp(p->Name, name)) {
                found = p;
                error = ERROR_SUCCESS;
                break;
            }
        }
    }
    ReleaseSRWLockShared(&g_perf_lock);
    SetLastError(error);
    return found;
}
#endif

ADVAPI ULONG WINAPI PerfDeleteInstance(HANDLE handle, PVOID instance)
{
    if (!started(handle))
        return ERROR_INVALID_HANDLE;
    if (!instance)
        return ERROR_INVALID_PARAMETER;
    AcquireSRWLockExclusive(&g_perf_lock);
    PERF_INSTANCE **link = &g_perf_instances;
    while (*link && *link != instance) {
      link = &(*link)->Next;
    }
    if (*link) {
      *link = (*link)->Next;
    }
    ReleaseSRWLockExclusive(&g_perf_lock);
    LocalFree(instance);
    return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI PerfSetCounterRefValue(HANDLE handle, PVOID instance, ULONG counter, PVOID address)
{
    if (!started(handle))
        return ERROR_INVALID_HANDLE;
    if (!instance || counter >= 64)
        return ERROR_INVALID_PARAMETER;
    ((PERF_INSTANCE *)instance)->Counters[counter] = address;
    return ERROR_SUCCESS;
}

/* the slot of a counter in an instance, by the id the template gave it. */
static ULONG counter_slot(const PERF_INSTANCE *instance, ULONG counter, ULONG size, ULONG *error)
{
    *error = ERROR_SUCCESS;
    for (ULONG i = 0; i < instance->Count; i++) {
        if (instance->CounterIds[i] != counter)
            continue;
        if (instance->CounterSizes[i] != size)
            *error = ERROR_INVALID_PARAMETER;
        return i;
    }
    /* an instance of a set the provider did not describe takes the counter number as the slot. */
    if (!instance->Count && counter < PERF_MAX_COUNTERS)
        return counter;
    *error = instance->Count ? ERROR_NOT_FOUND : ERROR_INVALID_PARAMETER;
    return 0;
}

typedef enum { COUNTER_SET, COUNTER_INCREMENT, COUNTER_DECREMENT } COUNTER_OPERATION;

static ULONG change_counter(HANDLE handle, PVOID instance_block, ULONG counter, ULONGLONG value, ULONG size,
                            COUNTER_OPERATION operation)
{
    if (!started(handle))
        return ERROR_INVALID_HANDLE;
    if (!instance_block)
        return ERROR_INVALID_PARAMETER;
    PERF_INSTANCE *instance = instance_block;
    ULONG error;
    ULONG slot = counter_slot(instance, counter, size, &error);
    if (error)
        return error;
    ULONGLONG mask = size == sizeof(ULONG) ? 0xFFFFFFFFull : ~0ull;
    if (operation == COUNTER_SET)
        __atomic_store_n(&instance->Values[slot], value & mask, __ATOMIC_RELAXED);
    else if (operation == COUNTER_INCREMENT)
        __atomic_fetch_add(&instance->Values[slot], value & mask, __ATOMIC_RELAXED);
    else
        __atomic_fetch_sub(&instance->Values[slot], value & mask, __ATOMIC_RELAXED);
    return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI PerfSetULongCounterValue(HANDLE handle, PVOID instance, ULONG counter, ULONG value)
{
    return change_counter(handle, instance, counter, value, sizeof(ULONG), COUNTER_SET);
}

ADVAPI ULONG WINAPI PerfSetULongLongCounterValue(HANDLE handle, PVOID instance, ULONG counter, ULONGLONG value)
{
    return change_counter(handle, instance, counter, value, sizeof(ULONGLONG), COUNTER_SET);
}

ADVAPI ULONG WINAPI PerfIncrementULongCounterValue(HANDLE handle, PVOID instance, ULONG counter, ULONG value)
{
    return change_counter(handle, instance, counter, value, sizeof(ULONG), COUNTER_INCREMENT);
}

ADVAPI ULONG WINAPI PerfIncrementULongLongCounterValue(HANDLE handle, PVOID instance, ULONG counter, ULONGLONG value)
{
    return change_counter(handle, instance, counter, value, sizeof(ULONGLONG), COUNTER_INCREMENT);
}

ADVAPI ULONG WINAPI PerfDecrementULongCounterValue(HANDLE handle, PVOID instance, ULONG counter, ULONG value)
{
    return change_counter(handle, instance, counter, value, sizeof(ULONG), COUNTER_DECREMENT);
}

ADVAPI ULONG WINAPI PerfDecrementULongLongCounterValue(HANDLE handle, PVOID instance, ULONG counter, ULONGLONG value)
{
    return change_counter(handle, instance, counter, value, sizeof(ULONGLONG), COUNTER_DECREMENT);
}

#define PERF_MAX_QUERY_ITEMS 64
#define PERF_COUNTER_BLOCK_SINGLE 1
#define PERF_COUNTER_BLOCK_ERROR 0

typedef struct PERF_COUNTER_ID_RAW {
  GUID CounterSetGuid;
  ULONG Status;
  ULONG Size;
  ULONG CounterId;
  ULONG InstanceId;
  ULONG Index;
  ULONG Reserved;
} PERF_COUNTER_ID_RAW;

typedef struct PERF_DATA_HEADER_RAW {
  ULONG TotalSize;
  ULONG NumCounters;
  LONGLONG PerfTimeStamp;
  LONGLONG PerfTime100NSec;
  LONGLONG PerfFreq;
  SYSTEMTIME SystemTime;
} PERF_DATA_HEADER_RAW;

typedef struct PERF_COUNTER_HEADER_RAW {
  ULONG Status;
  ULONG Type;
  ULONG Size;
  ULONG Reserved;
} PERF_COUNTER_HEADER_RAW;

typedef struct PERF_COUNTER_DATA_RAW {
  ULONG DataSize;
  ULONG Size;
} PERF_COUNTER_DATA_RAW;

typedef struct PERF_INSTANCE_HEADER_RAW {
  ULONG Size;
  ULONG InstanceId;
} PERF_INSTANCE_HEADER_RAW;

typedef struct PERF_QUERY_ITEM {
  GUID CounterSetGuid;
  ULONG CounterId;
  ULONG InstanceId;
  ULONG Index;
  BOOL Active;
} PERF_QUERY_ITEM;

typedef struct PERF_QUERY {
  struct PERF_QUERY *Next;
  ULONG NextIndex;
  PERF_QUERY_ITEM Items[PERF_MAX_QUERY_ITEMS];
} PERF_QUERY;

static PERF_QUERY *g_perf_queries = nullptr;

static PERF_QUERY *query_of(HANDLE handle)
{
  for (PERF_QUERY *q = g_perf_queries; q; q = q->Next) {
    if (q == handle) {
      return q;
    }
  }
  return nullptr;
}

static BOOL perf_local_machine(LPCWSTR machine)
{
  if (!machine || !*machine) {
    return TRUE;
  }
  return AdvIsLocalSystem(machine);
}

static PERF_SET *perf_find_set_locked(const GUID *set_guid, GUID *prov_guid)
{
  for (PERF_PROVIDER *p = g_providers; p; p = p->Next) {
    for (PERF_SET *s = p->Sets; s; s = s->Next) {
      if (memcmp(&s->Id, set_guid, sizeof(GUID)) == 0) {
        if (prov_guid) {
          *prov_guid = p->Id;
        }
        return s;
      }
    }
  }
  return nullptr;
}

ADVAPI ULONG WINAPI PerfOpenQueryHandle(LPCWSTR machine, HANDLE *query)
{
  if (!query) {
    return ERROR_INVALID_PARAMETER;
  }
  *query = nullptr;
  if (!perf_local_machine(machine)) {
    return ERROR_BAD_NETPATH;
  }
  PERF_QUERY *q = LocalAlloc(LPTR, sizeof(*q));
  if (!q) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  AcquireSRWLockExclusive(&g_perf_lock);
  q->Next = g_perf_queries;
  g_perf_queries = q;
  ReleaseSRWLockExclusive(&g_perf_lock);
  *query = q;
  return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI PerfCloseQueryHandle(HANDLE query)
{
  AcquireSRWLockExclusive(&g_perf_lock);
  PERF_QUERY **link = &g_perf_queries;
  while (*link && *link != query) {
    link = &(*link)->Next;
  }
  PERF_QUERY *q = *link;
  if (q) {
    *link = q->Next;
  }
  ReleaseSRWLockExclusive(&g_perf_lock);
  if (!q) {
    return ERROR_INVALID_HANDLE;
  }
  LocalFree(q);
  return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI PerfAddCounters(
  HANDLE query, PVOID counters, DWORD size)
{
  if (!counters || size < sizeof(PERF_COUNTER_ID_RAW)) {
    return ERROR_INVALID_PARAMETER;
  }
  AcquireSRWLockExclusive(&g_perf_lock);
  PERF_QUERY *q = query_of(query);
  if (!q) {
    ReleaseSRWLockExclusive(&g_perf_lock);
    return ERROR_INVALID_HANDLE;
  }

  DWORD off = 0;
  while (off + sizeof(PERF_COUNTER_ID_RAW) <= size) {
    PERF_COUNTER_ID_RAW *rec = (PERF_COUNTER_ID_RAW *)((BYTE *)counters + off);
    if (rec->Size < sizeof(PERF_COUNTER_ID_RAW) || off + rec->Size > size) {
      ReleaseSRWLockExclusive(&g_perf_lock);
      return ERROR_INVALID_PARAMETER;
    }

    PERF_SET *set = perf_find_set_locked(&rec->CounterSetGuid, nullptr);
    if (!set) {
      rec->Status = ERROR_NOT_FOUND;
    }
    else {
      DWORD slot = PERF_MAX_QUERY_ITEMS;
      for (DWORD i = 0; i < PERF_MAX_QUERY_ITEMS; i++) {
        if (!q->Items[i].Active) {
          slot = i;
          break;
        }
      }
      if (slot == PERF_MAX_QUERY_ITEMS) {
        rec->Status = ERROR_NOT_ENOUGH_MEMORY;
      }
      else {
        q->Items[slot].CounterSetGuid = rec->CounterSetGuid;
        q->Items[slot].CounterId = rec->CounterId;
        q->Items[slot].InstanceId = rec->InstanceId;
        q->Items[slot].Index = q->NextIndex++;
        q->Items[slot].Active = TRUE;
        rec->Index = q->Items[slot].Index;
        rec->Status = ERROR_SUCCESS;
      }
    }
    off += (rec->Size + 7u) & ~7u;
  }
  ReleaseSRWLockExclusive(&g_perf_lock);
  return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI PerfDeleteCounters(
  HANDLE query, PVOID counters, DWORD size)
{
  if (!counters || size < sizeof(PERF_COUNTER_ID_RAW)) {
    return ERROR_INVALID_PARAMETER;
  }
  AcquireSRWLockExclusive(&g_perf_lock);
  PERF_QUERY *q = query_of(query);
  if (!q) {
    ReleaseSRWLockExclusive(&g_perf_lock);
    return ERROR_INVALID_HANDLE;
  }

  DWORD off = 0;
  while (off + sizeof(PERF_COUNTER_ID_RAW) <= size) {
    PERF_COUNTER_ID_RAW *rec = (PERF_COUNTER_ID_RAW *)((BYTE *)counters + off);
    if (rec->Size < sizeof(PERF_COUNTER_ID_RAW) || off + rec->Size > size) {
      ReleaseSRWLockExclusive(&g_perf_lock);
      return ERROR_INVALID_PARAMETER;
    }
    BOOL found = FALSE;
    for (DWORD i = 0; i < PERF_MAX_QUERY_ITEMS; i++) {
      if (q->Items[i].Active &&
          memcmp(
            &q->Items[i].CounterSetGuid, &rec->CounterSetGuid, sizeof(GUID)) ==
            0 &&
          q->Items[i].CounterId == rec->CounterId) {
        q->Items[i].Active = FALSE;
        found = TRUE;
        break;
      }
    }
    rec->Status = found ? ERROR_SUCCESS : ERROR_NOT_FOUND;
    off += (rec->Size + 7u) & ~7u;
  }
  ReleaseSRWLockExclusive(&g_perf_lock);
  return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI PerfEnumerateCounterSet(
  LPCWSTR machine, PGUID ids, DWORD count, LPDWORD actual)
{
  if (!actual) {
    return ERROR_INVALID_PARAMETER;
  }
  if (!perf_local_machine(machine)) {
    return ERROR_BAD_NETPATH;
  }
  AcquireSRWLockShared(&g_perf_lock);
  DWORD total = 0;
  for (PERF_PROVIDER *p = g_providers; p; p = p->Next) {
    for (PERF_SET *s = p->Sets; s; s = s->Next) {
      if (ids && total < count) {
        ids[total] = s->Id;
      }
      total++;
    }
  }
  ReleaseSRWLockShared(&g_perf_lock);
  *actual = total;
  if (total > count || (total > 0 && !ids)) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI PerfEnumerateCounterSetInstances(
  LPCWSTR machine, const GUID *set_guid, PVOID instances, DWORD size,
  LPDWORD actual)
{
  if (!set_guid || !actual) {
    return ERROR_INVALID_PARAMETER;
  }
  if (!perf_local_machine(machine)) {
    return ERROR_BAD_NETPATH;
  }

  AcquireSRWLockShared(&g_perf_lock);
  DWORD needed = 0;
  for (PERF_INSTANCE *inst = g_perf_instances; inst; inst = inst->Next) {
    if (memcmp(&inst->CounterSet, set_guid, sizeof(GUID)) != 0) {
      continue;
    }
    DWORD rec_sz =
      (DWORD)((sizeof(PERF_INSTANCE_HEADER_RAW) + inst->InstanceNameSize + 7u) &
              ~7u);
    if (instances && needed + rec_sz <= size) {
      PERF_INSTANCE_HEADER_RAW *hdr =
        (PERF_INSTANCE_HEADER_RAW *)((BYTE *)instances + needed);
      memset(hdr, 0, rec_sz);
      hdr->Size = rec_sz;
      hdr->InstanceId = inst->InstanceId;
      memcpy(hdr + 1, inst->Name, inst->InstanceNameSize);
    }
    needed += rec_sz;
  }
  ReleaseSRWLockShared(&g_perf_lock);

  *actual = needed;
  if (needed > size || (needed > 0 && !instances)) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI PerfQueryCounterInfo(
  HANDLE query, PVOID counters, DWORD size, LPDWORD needed)
{
  if (!needed) {
    return ERROR_INVALID_PARAMETER;
  }
  AcquireSRWLockShared(&g_perf_lock);
  PERF_QUERY *q = query_of(query);
  if (!q) {
    ReleaseSRWLockShared(&g_perf_lock);
    return ERROR_INVALID_HANDLE;
  }
  DWORD active = 0;
  for (DWORD i = 0; i < PERF_MAX_QUERY_ITEMS; i++) {
    if (q->Items[i].Active) {
      active++;
    }
  }
  DWORD req = active * (DWORD)sizeof(PERF_COUNTER_ID_RAW);
  *needed = req;
  if (req > size || (req > 0 && !counters)) {
    ReleaseSRWLockShared(&g_perf_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  PERF_COUNTER_ID_RAW *out = (PERF_COUNTER_ID_RAW *)counters;
  DWORD idx = 0;
  for (DWORD i = 0; i < PERF_MAX_QUERY_ITEMS; i++) {
    if (!q->Items[i].Active) {
      continue;
    }
    memset(&out[idx], 0, sizeof(out[idx]));
    out[idx].CounterSetGuid = q->Items[i].CounterSetGuid;
    out[idx].Size = sizeof(PERF_COUNTER_ID_RAW);
    out[idx].CounterId = q->Items[i].CounterId;
    out[idx].InstanceId = q->Items[i].InstanceId;
    out[idx].Index = q->Items[i].Index;
    idx++;
  }
  ReleaseSRWLockShared(&g_perf_lock);
  return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI PerfQueryCounterData(
  HANDLE query, PVOID data_block, DWORD size, LPDWORD needed)
{
  if (!needed) {
    return ERROR_INVALID_PARAMETER;
  }
  AcquireSRWLockShared(&g_perf_lock);
  PERF_QUERY *q = query_of(query);
  if (!q) {
    ReleaseSRWLockShared(&g_perf_lock);
    return ERROR_INVALID_HANDLE;
  }

  DWORD active = 0;
  for (DWORD i = 0; i < PERF_MAX_QUERY_ITEMS; i++) {
    if (q->Items[i].Active) {
      active++;
    }
  }
  DWORD item_sz = (DWORD)(sizeof(PERF_COUNTER_HEADER_RAW) +
                          sizeof(PERF_COUNTER_DATA_RAW) + sizeof(ULONGLONG));
  DWORD total_sz = (DWORD)sizeof(PERF_DATA_HEADER_RAW) + active * item_sz;
  *needed = total_sz;
  if (!data_block || size < total_sz) {
    ReleaseSRWLockShared(&g_perf_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  PERF_DATA_HEADER_RAW *hdr = (PERF_DATA_HEADER_RAW *)data_block;
  memset(hdr, 0, total_sz);
  hdr->TotalSize = total_sz;
  hdr->NumCounters = active;
  LARGE_INTEGER freq = {}, now = {};
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&now);
  hdr->PerfFreq = freq.QuadPart;
  hdr->PerfTimeStamp = now.QuadPart;
  FILETIME ft = {};
  GetSystemTimeAsFileTime(&ft);
  hdr->PerfTime100NSec =
    ((LONGLONG)ft.dwHighDateTime << 32) | (LONGLONG)ft.dwLowDateTime;
  GetSystemTime(&hdr->SystemTime);

  BYTE *dst = (BYTE *)(hdr + 1);
  for (DWORD i = 0; i < PERF_MAX_QUERY_ITEMS; i++) {
    if (!q->Items[i].Active) {
      continue;
    }
    PERF_COUNTER_HEADER_RAW *ch = (PERF_COUNTER_HEADER_RAW *)dst;
    PERF_COUNTER_DATA_RAW *cd = (PERF_COUNTER_DATA_RAW *)(ch + 1);
    ULONGLONG *val = (ULONGLONG *)(cd + 1);
    ch->Size = item_sz;
    ch->Type = PERF_COUNTER_BLOCK_SINGLE;
    ch->Status = ERROR_SUCCESS;
    cd->DataSize = sizeof(ULONGLONG);
    cd->Size = (DWORD)(sizeof(*cd) + sizeof(ULONGLONG));
    *val = 0;
    for (PERF_INSTANCE *inst = g_perf_instances; inst; inst = inst->Next) {
      if (memcmp(
            &inst->CounterSet, &q->Items[i].CounterSetGuid, sizeof(GUID)) !=
          0) {
        continue;
      }
      ULONG err = ERROR_SUCCESS;
      ULONG slot = counter_slot(
        inst, q->Items[i].CounterId, sizeof(ULONGLONG), &err);
      if (err == ERROR_INVALID_PARAMETER) {
        slot = counter_slot(inst, q->Items[i].CounterId, sizeof(ULONG), &err);
      }
      if (err == ERROR_SUCCESS) {
        *val = __atomic_load_n(&inst->Values[slot], __ATOMIC_RELAXED);
        break;
      }
    }
    dst += item_sz;
  }

  ReleaseSRWLockShared(&g_perf_lock);
  return ERROR_SUCCESS;
}

ADVAPI ULONG WINAPI PerfQueryCounterSetRegistrationInfo(
  LPCWSTR machine, const GUID *set_guid, DWORD request_code,
  DWORD request_lang, LPBYTE buf, DWORD size, LPDWORD actual)
{
  (void)request_lang;
  if (!set_guid || !actual) {
    return ERROR_INVALID_PARAMETER;
  }
  if (!perf_local_machine(machine)) {
    return ERROR_BAD_NETPATH;
  }
  AcquireSRWLockShared(&g_perf_lock);
  GUID prov_guid = {};
  PERF_SET *set = perf_find_set_locked(set_guid, &prov_guid);
  if (!set) {
    ReleaseSRWLockShared(&g_perf_lock);
    return ERROR_NOT_FOUND;
  }

  if (request_code == 1) {
    DWORD req = (DWORD)sizeof(PERF_SET_HEADER);
    *actual = req;
    if (!buf || size < req) {
      ReleaseSRWLockShared(&g_perf_lock);
      return ERROR_NOT_ENOUGH_MEMORY;
    }
    PERF_SET_HEADER *h = (PERF_SET_HEADER *)buf;
    h->CounterSetGuid = set->Id;
    h->ProviderGuid = prov_guid;
    h->NumCounters = set->Count;
    h->InstanceType = 0;
    ReleaseSRWLockShared(&g_perf_lock);
    return ERROR_SUCCESS;
  }

  if (request_code == 2) {
    DWORD req = set->Count * (DWORD)sizeof(PERF_COUNTER_RECORD);
    *actual = req;
    if (req > size || (req > 0 && !buf)) {
      ReleaseSRWLockShared(&g_perf_lock);
      return ERROR_NOT_ENOUGH_MEMORY;
    }
    PERF_COUNTER_RECORD *recs = (PERF_COUNTER_RECORD *)buf;
    for (ULONG i = 0; i < set->Count; i++) {
      memset(&recs[i], 0, sizeof(recs[i]));
      recs[i].CounterId = set->CounterIds[i];
      recs[i].Size = set->CounterSizes[i];
    }
    ReleaseSRWLockShared(&g_perf_lock);
    return ERROR_SUCCESS;
  }

  ReleaseSRWLockShared(&g_perf_lock);
  *actual = 0;
  return ERROR_NOT_FOUND;
}
