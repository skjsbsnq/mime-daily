#include <mime/ntapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winnls.h>

#define AVRT_MAGIC 0x54525641u
#define AVRT_MAX_NAME 64

#define AVRT_TYPE_THREAD 1
#define AVRT_TYPE_TASK_INDEX 2

#define AVRT_CAT_LOW 1
#define AVRT_CAT_MEDIUM 2
#define AVRT_CAT_HIGH 3

#ifndef ERROR_SERVICE_DISABLED
#define ERROR_SERVICE_DISABLED 1058L
#endif
#ifndef ERROR_INVALID_TASK_NAME
#define ERROR_INVALID_TASK_NAME 1550L
#endif
#ifndef ERROR_INVALID_TASK_INDEX
#define ERROR_INVALID_TASK_INDEX 1551L
#endif

typedef struct AVRT_HANDLE {
  LIST_ENTRY Link;
  ULONG Magic;
  ULONG Type;
  DWORD TaskIndex;
  DWORD ThreadId;
  int SavedPriority;
  ULONG Category;
  ULONG TaskPriority;
  WCHAR TaskName[AVRT_MAX_NAME];
} AVRT_HANDLE;

static SRWLOCK g_lock = SRWLOCK_INIT;
static LIST_ENTRY g_handles = {&g_handles, &g_handles};
static DWORD g_next_task_index = 1;

static WCHAR fold_ascii(WCHAR c) {
  return c >= L'A' && c <= L'Z' ? (WCHAR)(c + 32) : c;
}

static BOOL wcs_equal_ci(LPCWSTR a, LPCWSTR b) {
  while (*a && *b) {
    if (fold_ascii(*a++) != fold_ascii(*b++))
      return FALSE;
  }
  return *a == 0 && *b == 0;
}

static SIZE_T wcs_len_bounded(LPCWSTR s, SIZE_T max) {
  SIZE_T n = 0;
  while (n < max && s[n])
    n++;
  return n;
}

static void init_ustr(UNICODE_STRING *u, LPCWSTR s) {
  SIZE_T len = 0;
  while (s[len])
    len++;
  u->Length = (USHORT)(len * sizeof(WCHAR));
  u->MaximumLength = (USHORT)((len + 1) * sizeof(WCHAR));
  u->Buffer = (PWSTR)s;
}

static NTSTATUS open_reg_key(HANDLE root, LPCWSTR path, HANDLE *out) {
  UNICODE_STRING name;
  OBJECT_ATTRIBUTES oa;
  init_ustr(&name, path);
  InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, root, nullptr);
  return NtOpenKey(out, KEY_READ, &oa);
}

#define AVRT_KEY_VALUE_PARTIAL_INFO 2

typedef struct AVRT_KV_PARTIAL {
  ULONG TitleIndex;
  ULONG Type;
  ULONG DataLength;
  UCHAR Data[1];
} AVRT_KV_PARTIAL;

static BOOL query_reg_dword(HANDLE key, LPCWSTR value_name, DWORD *out) {
  UCHAR buf[64];
  UNICODE_STRING name;
  ULONG ret = 0;
  init_ustr(&name, value_name);
  if (!NT_SUCCESS(NtQueryValueKey(key, &name, AVRT_KEY_VALUE_PARTIAL_INFO, buf,
                                  sizeof(buf), &ret))) {
    return FALSE;
  }
  AVRT_KV_PARTIAL *info = (AVRT_KV_PARTIAL *)buf;
  if (info->Type != REG_DWORD || info->DataLength < sizeof(DWORD))
    return FALSE;
  memcpy(out, info->Data, sizeof(DWORD));
  return TRUE;
}

static BOOL query_reg_string(HANDLE key, LPCWSTR value_name, WCHAR *out,
                             ULONG out_chars) {
  UCHAR buf[128];
  UNICODE_STRING name;
  ULONG ret = 0;
  init_ustr(&name, value_name);
  if (!NT_SUCCESS(NtQueryValueKey(key, &name, AVRT_KEY_VALUE_PARTIAL_INFO, buf,
                                  sizeof(buf), &ret))) {
    return FALSE;
  }
  AVRT_KV_PARTIAL *info = (AVRT_KV_PARTIAL *)buf;
  if (info->Type != REG_SZ || info->DataLength < sizeof(WCHAR))
    return FALSE;
  ULONG chars = info->DataLength / sizeof(WCHAR);
  if (chars >= out_chars)
    chars = out_chars - 1;
  memcpy(out, info->Data, chars * sizeof(WCHAR));
  out[chars] = 0;
  return TRUE;
}

static ULONG read_system_responsiveness(void) {
  static const WCHAR k_profile[] =
      L"\\Registry\\Machine\\Software\\Microsoft\\Windows NT\\"
      L"CurrentVersion\\Multimedia\\SystemProfile";
  HANDLE key = nullptr;
  if (!NT_SUCCESS(open_reg_key(nullptr, k_profile, &key)))
    return 20;
  DWORD raw = 20;
  if (!query_reg_dword(key, L"SystemResponsiveness", &raw))
    raw = 20;
  NtClose(key);
  if (raw < 10 || raw > 100)
    return 20;
  return 10 * (raw / 10);
}

static BOOL lookup_task(LPCWSTR task_name, ULONG *category_out,
                        ULONG *priority_out) {
  if (!task_name || !task_name[0])
    return FALSE;
  SIZE_T len = wcs_len_bounded(task_name, AVRT_MAX_NAME);
  if (len == 0 || len >= AVRT_MAX_NAME)
    return FALSE;
  for (SIZE_T i = 0; i < len; i++) {
    if (task_name[i] == L'\\' || task_name[i] == L'/')
      return FALSE;
  }
  static const WCHAR k_tasks[] =
      L"\\Registry\\Machine\\Software\\Microsoft\\Windows NT\\"
      L"CurrentVersion\\Multimedia\\SystemProfile\\Tasks";
  HANDLE tasks_key = nullptr;
  if (!NT_SUCCESS(open_reg_key(nullptr, k_tasks, &tasks_key)))
    return FALSE;
  HANDLE task_key = nullptr;
  NTSTATUS st = open_reg_key(tasks_key, task_name, &task_key);
  NtClose(tasks_key);
  if (!NT_SUCCESS(st))
    return FALSE;
  DWORD prio = 1;
  if (query_reg_dword(task_key, L"Priority", &prio)) {
    if (prio < 1)
      prio = 1;
    else if (prio > 8)
      prio = 8;
  }
  ULONG cat = AVRT_CAT_MEDIUM;
  WCHAR cat_str[32];
  if (query_reg_string(task_key, L"Scheduling Category", cat_str,
                       RTL_NUMBER_OF(cat_str))) {
    if (wcs_equal_ci(cat_str, L"High"))
      cat = AVRT_CAT_HIGH;
    else if (wcs_equal_ci(cat_str, L"Low"))
      cat = AVRT_CAT_LOW;
    else
      cat = AVRT_CAT_MEDIUM;
  }
  NtClose(task_key);
  *category_out = cat;
  *priority_out = prio;
  return TRUE;
}

static int compute_win32_priority(ULONG category, ULONG task_priority,
                                  int relative) {
  if (category == AVRT_CAT_HIGH) {
    if (relative >= 0)
      return THREAD_PRIORITY_TIME_CRITICAL;
    return relative == -1 ? THREAD_PRIORITY_HIGHEST
                          : THREAD_PRIORITY_ABOVE_NORMAL;
  }
  if (category == AVRT_CAT_MEDIUM) {
    if (relative >= 2)
      return THREAD_PRIORITY_TIME_CRITICAL;
    if (relative == 1)
      return THREAD_PRIORITY_HIGHEST;
    if (relative == 0) {
      return task_priority >= 6 ? THREAD_PRIORITY_HIGHEST
                                : THREAD_PRIORITY_ABOVE_NORMAL;
    }
    return relative == -1 ? THREAD_PRIORITY_NORMAL
                          : THREAD_PRIORITY_BELOW_NORMAL;
  }
  if (relative < THREAD_PRIORITY_LOWEST)
    return THREAD_PRIORITY_LOWEST;
  if (relative > THREAD_PRIORITY_HIGHEST)
    return THREAD_PRIORITY_HIGHEST;
  return relative;
}

static BOOL ansi_to_wide(LPCSTR src, WCHAR *dst, int dst_chars) {
  if (!src)
    return FALSE;
  int n = MultiByteToWideChar(CP_ACP, 0, src, -1, dst, dst_chars);
  return n > 0 && n <= dst_chars;
}

static AVRT_HANDLE *find_handle_locked(HANDLE h) {
  if (!h || h == INVALID_HANDLE_VALUE)
    return nullptr;
  for (LIST_ENTRY *e = g_handles.Flink; e != &g_handles; e = e->Flink) {
    AVRT_HANDLE *item = CONTAINING_RECORD(e, AVRT_HANDLE, Link);
    if (item == (AVRT_HANDLE *)h && item->Magic == AVRT_MAGIC)
      return item;
  }
  return nullptr;
}

static BOOL task_index_exists_locked(DWORD idx, LPCWSTR task_name) {
  for (LIST_ENTRY *e = g_handles.Flink; e != &g_handles; e = e->Flink) {
    AVRT_HANDLE *item = CONTAINING_RECORD(e, AVRT_HANDLE, Link);
    if (item->TaskIndex == idx)
      return wcs_equal_ci(item->TaskName, task_name);
  }
  return FALSE;
}

static DWORD alloc_task_index_locked(void) {
  for (;;) {
    DWORD idx = g_next_task_index++;
    if (idx == 0 || idx == (DWORD)-1)
      continue;
    BOOL used = FALSE;
    for (LIST_ENTRY *e = g_handles.Flink; e != &g_handles; e = e->Flink) {
      if (CONTAINING_RECORD(e, AVRT_HANDLE, Link)->TaskIndex == idx) {
        used = TRUE;
        break;
      }
    }
    if (!used)
      return idx;
  }
}

static HANDLE connect_client(LPCWSTR first, LPCWSTR second, DWORD *index,
                             ULONG type) {
  if (!first || !index) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }
  ULONG cat1 = 0, prio1 = 0;
  if (!lookup_task(first, &cat1, &prio1)) {
    SetLastError(ERROR_INVALID_TASK_NAME);
    return nullptr;
  }
  LPCWSTR chosen = first;
  ULONG cat = cat1, prio = prio1;
  if (second) {
    ULONG cat2 = 0, prio2 = 0;
    if (!lookup_task(second, &cat2, &prio2)) {
      SetLastError(ERROR_INVALID_TASK_NAME);
      return nullptr;
    }
    if (cat2 > cat1 || (cat2 == cat1 && prio2 > prio1)) {
      chosen = second;
      cat = cat2;
      prio = prio2;
    }
  }
  DWORD requested = *index;
  if (requested == (DWORD)-1)
    requested = 0;
  AVRT_HANDLE *h =
      HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(AVRT_HANDLE));
  if (!h) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }
  SIZE_T nlen = wcs_len_bounded(chosen, AVRT_MAX_NAME - 1);
  memcpy(h->TaskName, chosen, nlen * sizeof(WCHAR));
  h->TaskName[nlen] = 0;
  h->Magic = AVRT_MAGIC;
  h->Type = type;
  h->Category = cat;
  h->TaskPriority = prio;
  h->ThreadId = type == AVRT_TYPE_THREAD ? GetCurrentThreadId() : 0;
  h->SavedPriority = THREAD_PRIORITY_NORMAL;

  AcquireSRWLockExclusive(&g_lock);
  if (requested != 0) {
    if (!task_index_exists_locked(requested, h->TaskName)) {
      ReleaseSRWLockExclusive(&g_lock);
      HeapFree(GetProcessHeap(), 0, h);
      SetLastError(ERROR_INVALID_TASK_INDEX);
      return nullptr;
    }
    h->TaskIndex = requested;
  }
  else {
    h->TaskIndex = alloc_task_index_locked();
  }
  InsertTailList(&g_handles, &h->Link);
  ReleaseSRWLockExclusive(&g_lock);

  if (type == AVRT_TYPE_THREAD) {
    int prev = GetThreadPriority(GetCurrentThread());
    h->SavedPriority =
        prev == THREAD_PRIORITY_ERROR_RETURN ? THREAD_PRIORITY_NORMAL : prev;
    SetThreadPriority(GetCurrentThread(),
                      compute_win32_priority(cat, prio, 0));
  }
  *index = h->TaskIndex;
  return (HANDLE)h;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved) {
  if (reason == DLL_PROCESS_ATTACH)
    DisableThreadLibraryCalls(module);
  return TRUE;
}

DECLSPEC_EXPORT HANDLE WINAPI AvSetMmThreadCharacteristicsW(LPCWSTR task,
                                                            DWORD *index) {
  return connect_client(task, nullptr, index, AVRT_TYPE_THREAD);
}

DECLSPEC_EXPORT HANDLE WINAPI AvSetMmThreadCharacteristicsA(LPCSTR task,
                                                            DWORD *index) {
  if (!task || !index) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }
  WCHAR wide[AVRT_MAX_NAME];
  if (!ansi_to_wide(task, wide, AVRT_MAX_NAME)) {
    SetLastError(ERROR_INVALID_TASK_NAME);
    return nullptr;
  }
  return connect_client(wide, nullptr, index, AVRT_TYPE_THREAD);
}

DECLSPEC_EXPORT HANDLE WINAPI AvSetMmMaxThreadCharacteristicsW(LPCWSTR first,
                                                               LPCWSTR second,
                                                               DWORD *index) {
  if (!first || !second || !index) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }
  return connect_client(first, second, index, AVRT_TYPE_THREAD);
}

DECLSPEC_EXPORT HANDLE WINAPI AvSetMmMaxThreadCharacteristicsA(LPCSTR first,
                                                               LPCSTR second,
                                                               DWORD *index) {
  if (!first || !second || !index) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }
  WCHAR w1[AVRT_MAX_NAME], w2[AVRT_MAX_NAME];
  if (!ansi_to_wide(first, w1, AVRT_MAX_NAME) ||
      !ansi_to_wide(second, w2, AVRT_MAX_NAME)) {
    SetLastError(ERROR_INVALID_TASK_NAME);
    return nullptr;
  }
  return connect_client(w1, w2, index, AVRT_TYPE_THREAD);
}

DECLSPEC_EXPORT BOOL WINAPI AvSetMmThreadPriority(HANDLE task, int priority) {
  if ((unsigned int)(priority + 2) > 4u) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (task == INVALID_HANDLE_VALUE)
    return SetThreadPriority(GetCurrentThread(), priority);
  AcquireSRWLockExclusive(&g_lock);
  AVRT_HANDLE *h = find_handle_locked(task);
  if (!h || h->Type != AVRT_TYPE_THREAD) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG cat = h->Category;
  ULONG prio = h->TaskPriority;
  DWORD tid = h->ThreadId;
  ReleaseSRWLockExclusive(&g_lock);
  if (tid != GetCurrentThreadId()) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return SetThreadPriority(GetCurrentThread(),
                           compute_win32_priority(cat, prio, priority));
}

DECLSPEC_EXPORT BOOL WINAPI AvRevertMmThreadCharacteristics(HANDLE task) {
  if (task == INVALID_HANDLE_VALUE)
    return TRUE;
  AcquireSRWLockExclusive(&g_lock);
  AVRT_HANDLE *h = find_handle_locked(task);
  if (!h) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  RemoveEntryList(&h->Link);
  h->Magic = 0;
  ULONG type = h->Type;
  DWORD tid = h->ThreadId;
  int saved = h->SavedPriority;
  ReleaseSRWLockExclusive(&g_lock);
  if (type == AVRT_TYPE_THREAD && tid == GetCurrentThreadId())
    SetThreadPriority(GetCurrentThread(), saved);
  HeapFree(GetProcessHeap(), 0, h);
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI AvQuerySystemResponsiveness(HANDLE task,
                                                        PULONG value) {
  if (!value) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (task == INVALID_HANDLE_VALUE) {
    *value = 100;
    return TRUE;
  }
  AcquireSRWLockExclusive(&g_lock);
  AVRT_HANDLE *h = find_handle_locked(task);
  ReleaseSRWLockExclusive(&g_lock);
  if (!h) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  *value = read_system_responsiveness();
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI AvQueryTaskIndexValue(HANDLE task, PULONG value) {
  if (!value) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (task == INVALID_HANDLE_VALUE) {
    *value = (ULONG)-1;
    return TRUE;
  }
  AcquireSRWLockExclusive(&g_lock);
  AVRT_HANDLE *h = find_handle_locked(task);
  DWORD idx = h ? h->TaskIndex : 0;
  ReleaseSRWLockExclusive(&g_lock);
  if (!h) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  *value = idx;
  return TRUE;
}

DECLSPEC_EXPORT HANDLE WINAPI AvThreadOpenTaskIndex(HANDLE task) {
  if (task == INVALID_HANDLE_VALUE)
    return INVALID_HANDLE_VALUE;
  WCHAR name[AVRT_MAX_NAME];
  DWORD idx = 0;
  AcquireSRWLockExclusive(&g_lock);
  AVRT_HANDLE *h = find_handle_locked(task);
  if (h && h->Type == AVRT_TYPE_THREAD) {
    idx = h->TaskIndex;
    memcpy(name, h->TaskName, sizeof(name));
  }
  else {
    h = nullptr;
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!h) {
    SetLastError(ERROR_INVALID_HANDLE);
    return nullptr;
  }
  return connect_client(name, nullptr, &idx, AVRT_TYPE_TASK_INDEX);
}

DECLSPEC_EXPORT HANDLE WINAPI AvCreateTaskIndex(LPCWSTR first, LPCWSTR second,
                                                DWORD *index) {
  return connect_client(first, second, index, AVRT_TYPE_TASK_INDEX);
}

DECLSPEC_EXPORT BOOL WINAPI AvSetMultimediaMode(HANDLE task, DWORD mode) {
  (void)mode;
  if (task == INVALID_HANDLE_VALUE)
    return TRUE;
  AcquireSRWLockExclusive(&g_lock);
  BOOL ok = find_handle_locked(task) != nullptr;
  ReleaseSRWLockExclusive(&g_lock);
  if (!ok)
    SetLastError(ERROR_INVALID_HANDLE);
  return ok;
}

DECLSPEC_EXPORT BOOL WINAPI AvTaskIndexYield(HANDLE task, ULONG period,
                                             ULONG flags) {
  (void)period;
  (void)flags;
  if (task == INVALID_HANDLE_VALUE)
    return TRUE;
  AcquireSRWLockExclusive(&g_lock);
  BOOL ok = find_handle_locked(task) != nullptr;
  ReleaseSRWLockExclusive(&g_lock);
  if (!ok)
    SetLastError(ERROR_INVALID_HANDLE);
  return ok;
}

DECLSPEC_EXPORT BOOL WINAPI AvTaskIndexYieldCancel(HANDLE task) {
  if (task == INVALID_HANDLE_VALUE)
    return TRUE;
  AcquireSRWLockExclusive(&g_lock);
  BOOL ok = find_handle_locked(task) != nullptr;
  ReleaseSRWLockExclusive(&g_lock);
  if (!ok)
    SetLastError(ERROR_INVALID_HANDLE);
  return ok;
}

static BOOL thread_ordering_disabled(void) {
  SetLastError(ERROR_SERVICE_DISABLED);
  return FALSE;
}

DECLSPEC_EXPORT BOOL WINAPI AvRtCreateThreadOrderingGroup(PHANDLE context,
                                                          PLARGE_INTEGER period,
                                                          GUID *guid,
                                                          PLARGE_INTEGER timeout) {
  (void)context;
  (void)period;
  (void)guid;
  (void)timeout;
  return thread_ordering_disabled();
}

DECLSPEC_EXPORT BOOL WINAPI AvRtCreateThreadOrderingGroupExA(
    PHANDLE context, PLARGE_INTEGER period, GUID *guid, PLARGE_INTEGER timeout,
    LPCSTR task) {
  (void)context;
  (void)period;
  (void)guid;
  (void)timeout;
  (void)task;
  return thread_ordering_disabled();
}

DECLSPEC_EXPORT BOOL WINAPI AvRtCreateThreadOrderingGroupExW(
    PHANDLE context, PLARGE_INTEGER period, GUID *guid, PLARGE_INTEGER timeout,
    LPCWSTR task) {
  (void)context;
  (void)period;
  (void)guid;
  (void)timeout;
  (void)task;
  return thread_ordering_disabled();
}

DECLSPEC_EXPORT BOOL WINAPI AvRtDeleteThreadOrderingGroup(HANDLE context) {
  (void)context;
  return thread_ordering_disabled();
}

DECLSPEC_EXPORT BOOL WINAPI AvRtJoinThreadOrderingGroup(PHANDLE context,
                                                        GUID *guid,
                                                        BOOL before) {
  (void)context;
  (void)guid;
  (void)before;
  return thread_ordering_disabled();
}

DECLSPEC_EXPORT BOOL WINAPI AvRtLeaveThreadOrderingGroup(HANDLE context) {
  (void)context;
  return thread_ordering_disabled();
}

DECLSPEC_EXPORT BOOL WINAPI AvRtWaitOnThreadOrderingGroup(HANDLE context) {
  (void)context;
  return thread_ordering_disabled();
}
