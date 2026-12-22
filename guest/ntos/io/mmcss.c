#include "../ntos.h"

#define MMCSS_TAG KI_TAG('M', 'm', 'C', 's')
#define MMCSS_MAX_NAME 64

#define MMCSS_TYPE_THREAD 1u
#define MMCSS_TYPE_TASK_INDEX 2u

#define MMCSS_CAT_LOW 1u
#define MMCSS_CAT_MEDIUM 2u
#define MMCSS_CAT_HIGH 3u

#define IOCTL_MMCSS_SET_PRIORITY 0x222003u
#define IOCTL_MMCSS_QUERY_RESPONSIVENESS 0x222007u
#define IOCTL_MMCSS_OPEN_TASK_INDEX 0x22200Fu
#define IOCTL_MMCSS_QUERY_TASK_INDEX_VALUE 0x222013u
#define IOCTL_MMCSS_TASK_INDEX_YIELD 0x222017u
#define IOCTL_MMCSS_TASK_INDEX_YIELD_CANCEL 0x22201Bu
#define IOCTL_MMCSS_SET_MULTIMEDIA_MODE 0x22201Fu

#define STATUS_INVALID_TASK_NAME_ ((NTSTATUS)0xC0000500L)
#define STATUS_INVALID_TASK_INDEX_ ((NTSTATUS)0xC0000501L)

#define KEY_READ_ 0x20019u
#define MMCSS_REG_SZ 1u
#define MMCSS_REG_DWORD 4u

/* the local kernel returns registry values in this layout. */
#ifndef KeyValuePartialInformation
#define KeyValuePartialInformation 2u
typedef struct _KEY_VALUE_PARTIAL_INFORMATION {
  ULONG TitleIndex;
  ULONG Type;
  ULONG DataLength;
  UCHAR Data[1];
} KEY_VALUE_PARTIAL_INFORMATION, *PKEY_VALUE_PARTIAL_INFORMATION;
#endif

/* Ea payload laid out by genuine avrt.dll for \Device\MMCSS\MmThread. */
typedef struct _MMCSS_THREAD_EA {
  ULONG NextEntryOffset;
  UCHAR Flags;
  UCHAR EaNameLength;
  USHORT EaValueLength;
  CHAR EaName[1];
  UCHAR Reserved[2];
  BOOLEAN HasSecondTask;
  ULONG TaskIndex;
  WCHAR TaskName[MMCSS_MAX_NAME];
  WCHAR SecondTaskName[MMCSS_MAX_NAME];
} MMCSS_THREAD_EA;

/* Ea payload laid out by genuine avrt.dll for \Device\MMCSS\TaskIndex. */
typedef struct _MMCSS_TASK_INDEX_EA {
  ULONG NextEntryOffset;
  UCHAR Flags;
  UCHAR EaNameLength;
  USHORT EaValueLength;
  CHAR EaName[1];
  UCHAR Reserved[2];
  BOOLEAN HasSecondTask;
  ULONG ExistingTaskIndex;
  ULONG64 Reserved2;
  WCHAR TaskName[MMCSS_MAX_NAME];
  WCHAR SecondTaskName[MMCSS_MAX_NAME];
} MMCSS_TASK_INDEX_EA;

static_assert(sizeof(MMCSS_THREAD_EA) == 0x110, "thread ea size");
static_assert(offsetof(MMCSS_THREAD_EA, HasSecondTask) == 0x0B,
              "thread ea second flag");
static_assert(offsetof(MMCSS_THREAD_EA, TaskIndex) == 0x0C,
              "thread ea task index");
static_assert(offsetof(MMCSS_THREAD_EA, TaskName) == 0x10,
              "thread ea task name");
static_assert(offsetof(MMCSS_THREAD_EA, SecondTaskName) == 0x90,
              "thread ea second task name");

static_assert(sizeof(MMCSS_TASK_INDEX_EA) == 0x118, "task index ea size");
static_assert(offsetof(MMCSS_TASK_INDEX_EA, HasSecondTask) == 0x0B,
              "task index ea second flag");
static_assert(offsetof(MMCSS_TASK_INDEX_EA, ExistingTaskIndex) == 0x0C,
              "task index ea existing index");
static_assert(offsetof(MMCSS_TASK_INDEX_EA, TaskName) == 0x18,
              "task index ea task name");
static_assert(offsetof(MMCSS_TASK_INDEX_EA, SecondTaskName) == 0x98,
              "task index ea second task name");

typedef struct _MMCSS_HANDLE {
  LIST_ENTRY Link;
  ULONG Type;
  ULONG TaskIndex;
  ULONG Category;
  ULONG TaskPriority;
  ULONG Mode;
  ULONG YieldPeriod;
  ULONG YieldFlags;
  BOOLEAN Yielding;
  BOOLEAN Active;
  PETHREAD Thread;
  LONG SavedPriority;
  WCHAR TaskName[MMCSS_MAX_NAME];
} MMCSS_HANDLE;

static FAST_MUTEX g_mmcss_lock;
static LIST_ENTRY g_mmcss_handles;
static ULONG g_mmcss_next_index = 1;

static WCHAR fold_ascii(WCHAR c)
{
  return c >= L'A' && c <= L'Z' ? (WCHAR)(c + 32) : c;
}

static BOOLEAN wcs_equal_ci(PCWSTR a, PCWSTR b)
{
  while (*a && *b) {
    if (fold_ascii(*a++) != fold_ascii(*b++))
      return FALSE;
  }
  return *a == 0 && *b == 0;
}

static BOOLEAN ustr_equal_ci(PCUNICODE_STRING u, PCWSTR lit)
{
  UNICODE_STRING other;
  RtlInitUnicodeString(&other, lit);
  return RtlEqualUnicodeString(u, &other, TRUE);
}

static SIZE_T wcs_len_bounded(PCWSTR s, SIZE_T max)
{
  SIZE_T n = 0;
  while (n < max && s[n])
    n++;
  return n;
}

static HANDLE open_reg_key(HANDLE root, PCWSTR path)
{
  UNICODE_STRING name;
  RtlInitUnicodeString(&name, path);
  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(&oa, &name,
                             OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, root,
                             nullptr);
  HANDLE key = nullptr;
  return NT_SUCCESS(ZwOpenKey(&key, KEY_READ_, &oa)) ? key : nullptr;
}

static BOOLEAN query_reg_dword(HANDLE key, PCWSTR value_name, ULONG *out)
{
  UCHAR buf[64];
  UNICODE_STRING name;
  RtlInitUnicodeString(&name, value_name);
  ULONG ret = 0;
  NTSTATUS st = ZwQueryValueKey(key, &name, KeyValuePartialInformation, buf,
                                sizeof(buf), &ret);
  if (!NT_SUCCESS(st))
    return FALSE;
  PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
  if (info->Type != MMCSS_REG_DWORD || info->DataLength < sizeof(ULONG))
    return FALSE;
  memcpy(out, info->Data, sizeof(ULONG));
  return TRUE;
}

static BOOLEAN query_reg_string(HANDLE key, PCWSTR value_name, WCHAR *out,
                                ULONG out_chars)
{
  UCHAR buf[128];
  UNICODE_STRING name;
  RtlInitUnicodeString(&name, value_name);
  ULONG ret = 0;
  NTSTATUS st = ZwQueryValueKey(key, &name, KeyValuePartialInformation, buf,
                                sizeof(buf), &ret);
  if (!NT_SUCCESS(st))
    return FALSE;
  PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
  if (info->Type != MMCSS_REG_SZ || info->DataLength < sizeof(WCHAR))
    return FALSE;
  ULONG chars = info->DataLength / sizeof(WCHAR);
  if (chars >= out_chars)
    chars = out_chars - 1;
  memcpy(out, info->Data, chars * sizeof(WCHAR));
  out[chars] = 0;
  return TRUE;
}

static ULONG read_system_responsiveness(void)
{
  static const WCHAR k_profile[] =
    L"\\Registry\\Machine\\Software\\Microsoft\\Windows NT\\"
    L"CurrentVersion\\Multimedia\\SystemProfile";
  HANDLE key = open_reg_key(nullptr, k_profile);
  if (!key)
    return 20;
  ULONG raw = 20;
  if (!query_reg_dword(key, L"SystemResponsiveness", &raw))
    raw = 20;
  ZwClose(key);
  if (raw < 10 || raw > 100)
    return 20;
  return 10 * (raw / 10);
}

static BOOLEAN lookup_task(PCWSTR task_name, ULONG *cat_out, ULONG *prio_out)
{
  if (!task_name || !task_name[0])
    return FALSE;
  SIZE_T len = wcs_len_bounded(task_name, MMCSS_MAX_NAME);
  if (len == 0 || len >= MMCSS_MAX_NAME)
    return FALSE;
  for (SIZE_T i = 0; i < len; i++) {
    if (task_name[i] == L'\\' || task_name[i] == L'/')
      return FALSE;
  }

  static const WCHAR k_tasks[] =
    L"\\Registry\\Machine\\Software\\Microsoft\\Windows NT\\"
    L"CurrentVersion\\Multimedia\\SystemProfile\\Tasks";
  HANDLE tasks_key = open_reg_key(nullptr, k_tasks);
  if (!tasks_key)
    return FALSE;
  HANDLE task_key = open_reg_key(tasks_key, task_name);
  ZwClose(tasks_key);
  if (!task_key)
    return FALSE;

  ULONG prio = 1;
  if (query_reg_dword(task_key, L"Priority", &prio)) {
    if (prio < 1)
      prio = 1;
    else if (prio > 8)
      prio = 8;
  }

  ULONG cat = MMCSS_CAT_MEDIUM;
  WCHAR cat_str[32];
  if (query_reg_string(task_key, L"Scheduling Category", cat_str,
                       RTL_NUMBER_OF(cat_str))) {
    if (wcs_equal_ci(cat_str, L"High"))
      cat = MMCSS_CAT_HIGH;
    else if (wcs_equal_ci(cat_str, L"Low"))
      cat = MMCSS_CAT_LOW;
    else
      cat = MMCSS_CAT_MEDIUM;
  }
  ZwClose(task_key);

  *cat_out = cat;
  *prio_out = prio;
  return TRUE;
}

static LONG compute_nt_priority(ULONG category, ULONG task_prio, LONG relative)
{
  LONG base;
  if (category == MMCSS_CAT_HIGH)
    base = 24;
  else if (category == MMCSS_CAT_MEDIUM)
    base = task_prio >= 6 ? 12 : 11;
  else
    base = 8;

  LONG prio = base + relative;
  if (prio < 1)
    prio = 1;
  else if (prio > 31)
    prio = 31;
  return prio;
}

static BOOLEAN task_index_exists_locked(ULONG idx, PCWSTR task_name)
{
  for (PLIST_ENTRY e = g_mmcss_handles.Flink; e != &g_mmcss_handles;
       e = e->Flink) {
    MMCSS_HANDLE *item = CONTAINING_RECORD(e, MMCSS_HANDLE, Link);
    if (item->TaskIndex == idx)
      return wcs_equal_ci(item->TaskName, task_name);
  }
  return FALSE;
}

static ULONG alloc_task_index_locked(void)
{
  for (;;) {
    ULONG idx = g_mmcss_next_index++;
    if (idx == 0 || idx == 0xFFFFFFFFu)
      continue;
    BOOLEAN used = FALSE;
    for (PLIST_ENTRY e = g_mmcss_handles.Flink; e != &g_mmcss_handles;
         e = e->Flink) {
      if (CONTAINING_RECORD(e, MMCSS_HANDLE, Link)->TaskIndex == idx) {
        used = TRUE;
        break;
      }
    }
    if (!used)
      return idx;
  }
}

static NTSTATUS complete_irp(PIRP irp, NTSTATUS status, ULONG_PTR information)
{
  irp->IoStatus.Status = status;
  irp->IoStatus.Information = information;
  IofCompleteRequest(irp, IO_NO_INCREMENT);
  return status;
}

static NTSTATUS open_task_index_handle(MMCSS_HANDLE *src, ULONG *out_handle)
{
  MMCSS_TASK_INDEX_EA ea;
  memset(&ea, 0, sizeof(ea));
  ea.ExistingTaskIndex = src->TaskIndex;
  memcpy(ea.TaskName, src->TaskName, sizeof(ea.TaskName));

  UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\MMCSS\\TaskIndex");
  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, nullptr,
                             nullptr);

  PETHREAD thread = PsCurrentThread();
  PVOID outer_ea = thread->CreateEa;
  ULONG outer_len = thread->CreateEaLength;
  thread->CreateEa = &ea;
  thread->CreateEaLength = sizeof(ea);

  HANDLE h = nullptr;
  IO_STATUS_BLOCK iosb = {};
  NTSTATUS st = IopCreateFile(&h, FILE_GENERIC_READ | SYNCHRONIZE, &oa, &iosb,
                              0, 0, FILE_OPEN, 0, KernelMode);

  thread->CreateEa = outer_ea;
  thread->CreateEaLength = outer_len;

  if (!NT_SUCCESS(st))
    return st;

  *out_handle = (ULONG)(ULONG_PTR)h;
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI mmcss_create(PDEVICE_OBJECT device, PIRP irp)
{
  (void)device;
  PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
  PFILE_OBJECT file = stack->FileObject;
  PVOID ea = irp->AssociatedIrp.SystemBuffer;
  ULONG ea_len = stack->Parameters.Create.EaLength;

  ULONG type = 0;
  PCWSTR first = nullptr;
  PCWSTR second = nullptr;
  ULONG requested = 0;
  BOOLEAN allow_existing = FALSE;

  if (ustr_equal_ci(&file->FileName, L"\\MmThread")) {
    if (!ea || ea_len < sizeof(MMCSS_THREAD_EA))
      return complete_irp(irp, STATUS_INVALID_PARAMETER, 0);
    MMCSS_THREAD_EA *tea = (MMCSS_THREAD_EA *)ea;
    type = MMCSS_TYPE_THREAD;
    first = tea->TaskName;
    second = tea->HasSecondTask ? tea->SecondTaskName : nullptr;
    requested = tea->TaskIndex;
    allow_existing = TRUE;
  }
  else if (ustr_equal_ci(&file->FileName, L"\\TaskIndex")) {
    if (!ea || ea_len < sizeof(MMCSS_TASK_INDEX_EA))
      return complete_irp(irp, STATUS_INVALID_PARAMETER, 0);
    MMCSS_TASK_INDEX_EA *iea = (MMCSS_TASK_INDEX_EA *)ea;
    type = MMCSS_TYPE_TASK_INDEX;
    first = iea->TaskName;
    second = iea->HasSecondTask ? iea->SecondTaskName : nullptr;
    if (irp->RequestorMode == KernelMode && iea->ExistingTaskIndex != 0) {
      requested = iea->ExistingTaskIndex;
      allow_existing = TRUE;
    }
  }
  else {
    return complete_irp(irp, STATUS_OBJECT_NAME_NOT_FOUND, 0);
  }

  ULONG cat1 = 0;
  ULONG prio1 = 0;
  if (!lookup_task(first, &cat1, &prio1))
    return complete_irp(irp, STATUS_INVALID_TASK_NAME_, 0);

  PCWSTR chosen = first;
  ULONG cat = cat1;
  ULONG prio = prio1;

  if (second) {
    ULONG cat2 = 0;
    ULONG prio2 = 0;
    if (!lookup_task(second, &cat2, &prio2))
      return complete_irp(irp, STATUS_INVALID_TASK_NAME_, 0);
    if (cat2 > cat1 || (cat2 == cat1 && prio2 > prio1)) {
      chosen = second;
      cat = cat2;
      prio = prio2;
    }
  }

  if (requested == 0xFFFFFFFFu)
    requested = 0;

  MMCSS_HANDLE *h = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*h), MMCSS_TAG);
  if (!h)
    return complete_irp(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
  memset(h, 0, sizeof(*h));

  SIZE_T nlen = wcs_len_bounded(chosen, MMCSS_MAX_NAME - 1);
  memcpy(h->TaskName, chosen, nlen * sizeof(WCHAR));
  h->TaskName[nlen] = 0;
  h->Type = type;
  h->Category = cat;
  h->TaskPriority = prio;
  h->Active = TRUE;

  ExAcquireFastMutex(&g_mmcss_lock);
  if (allow_existing && requested != 0) {
    if (!task_index_exists_locked(requested, h->TaskName)) {
      ExReleaseFastMutex(&g_mmcss_lock);
      ExFreePool(h);
      return complete_irp(irp, STATUS_INVALID_TASK_INDEX_, 0);
    }
    h->TaskIndex = requested;
  }
  else {
    h->TaskIndex = alloc_task_index_locked();
  }
  InsertTailList(&g_mmcss_handles, &h->Link);
  ExReleaseFastMutex(&g_mmcss_lock);

  if (type == MMCSS_TYPE_THREAD) {
    PETHREAD thread = PsCurrentThread();
    ObReferenceObject(thread);
    h->Thread = thread;
    h->SavedPriority = thread->Tcb.Priority;
    KiSetPriorityThread(&thread->Tcb, (int)compute_nt_priority(cat, prio, 0));
  }

  file->FsContext2 = h;
  /* Genuine avrt.dll reads the task index from IoStatus.Information. */
  return complete_irp(irp, STATUS_SUCCESS, h->TaskIndex);
}

static void deactivate_handle(MMCSS_HANDLE *h)
{
  PETHREAD thread = nullptr;
  LONG saved = 0;

  ExAcquireFastMutex(&g_mmcss_lock);
  if (h->Active) {
    h->Active = FALSE;
    RemoveEntryList(&h->Link);
    InitializeListHead(&h->Link);
    if (h->Type == MMCSS_TYPE_THREAD && h->Thread) {
      thread = h->Thread;
      saved = h->SavedPriority;
      h->Thread = nullptr;
    }
  }
  ExReleaseFastMutex(&g_mmcss_lock);

  if (thread) {
    if (saved >= 1 && saved <= 31)
      KiSetPriorityThread(&thread->Tcb, (int)saved);
    ObDereferenceObject(thread);
  }
}

static NTSTATUS NTAPI mmcss_cleanup(PDEVICE_OBJECT device, PIRP irp)
{
  (void)device;
  PFILE_OBJECT file = IoGetCurrentIrpStackLocation(irp)->FileObject;
  MMCSS_HANDLE *h = file->FsContext2;
  if (h)
    deactivate_handle(h);
  return complete_irp(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI mmcss_close(PDEVICE_OBJECT device, PIRP irp)
{
  (void)device;
  PFILE_OBJECT file = IoGetCurrentIrpStackLocation(irp)->FileObject;
  MMCSS_HANDLE *h = file->FsContext2;
  if (h) {
    deactivate_handle(h);
    file->FsContext2 = nullptr;
    ExFreePool(h);
  }
  return complete_irp(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS NTAPI mmcss_device_control(PDEVICE_OBJECT device, PIRP irp)
{
  (void)device;
  PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
  PFILE_OBJECT file = stack->FileObject;
  MMCSS_HANDLE *h = file->FsContext2;
  if (!h)
    return complete_irp(irp, STATUS_INVALID_HANDLE, 0);

  ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
  ULONG in_len = stack->Parameters.DeviceIoControl.InputBufferLength;
  ULONG out_len = stack->Parameters.DeviceIoControl.OutputBufferLength;
  PVOID buf = irp->AssociatedIrp.SystemBuffer;
  NTSTATUS status = STATUS_SUCCESS;
  ULONG_PTR information = 0;

  switch (code) {
  case IOCTL_MMCSS_SET_PRIORITY: {
    if (h->Type != MMCSS_TYPE_THREAD) {
      status = STATUS_INVALID_HANDLE;
      break;
    }
    if (!buf || in_len < sizeof(LONG)) {
      status = STATUS_INFO_LENGTH_MISMATCH;
      break;
    }
    LONG relative = 0;
    memcpy(&relative, buf, sizeof(relative));
    if (relative < -2 || relative > 2) {
      status = STATUS_INVALID_PARAMETER;
      break;
    }
    if (h->Thread != PsCurrentThread()) {
      status = STATUS_INVALID_HANDLE;
      break;
    }
    KiSetPriorityThread(
      &h->Thread->Tcb,
      (int)compute_nt_priority(h->Category, h->TaskPriority, relative));
    break;
  }
  case IOCTL_MMCSS_QUERY_RESPONSIVENESS: {
    if (!buf || out_len < sizeof(ULONG)) {
      status = STATUS_BUFFER_TOO_SMALL;
      break;
    }
    ULONG resp = read_system_responsiveness();
    memcpy(buf, &resp, sizeof(resp));
    information = sizeof(resp);
    break;
  }
  case IOCTL_MMCSS_OPEN_TASK_INDEX: {
    if (h->Type != MMCSS_TYPE_THREAD) {
      status = STATUS_INVALID_HANDLE;
      break;
    }
    if (!buf || out_len < sizeof(ULONG)) {
      status = STATUS_BUFFER_TOO_SMALL;
      break;
    }
    ULONG out_handle = 0;
    status = open_task_index_handle(h, &out_handle);
    if (NT_SUCCESS(status)) {
      memcpy(buf, &out_handle, sizeof(out_handle));
      information = sizeof(out_handle);
    }
    break;
  }
  case IOCTL_MMCSS_QUERY_TASK_INDEX_VALUE: {
    if (!buf || out_len < sizeof(ULONG)) {
      status = STATUS_BUFFER_TOO_SMALL;
      break;
    }
    ULONG idx = h->TaskIndex;
    memcpy(buf, &idx, sizeof(idx));
    information = sizeof(idx);
    break;
  }
  case IOCTL_MMCSS_TASK_INDEX_YIELD: {
    if (!buf || in_len < 2 * sizeof(ULONG)) {
      status = STATUS_INFO_LENGTH_MISMATCH;
      break;
    }
    ULONG args[2];
    memcpy(args, buf, sizeof(args));
    ExAcquireFastMutex(&g_mmcss_lock);
    h->YieldPeriod = args[0];
    h->YieldFlags = args[1];
    h->Yielding = TRUE;
    ExReleaseFastMutex(&g_mmcss_lock);
    break;
  }
  case IOCTL_MMCSS_TASK_INDEX_YIELD_CANCEL: {
    ExAcquireFastMutex(&g_mmcss_lock);
    h->Yielding = FALSE;
    ExReleaseFastMutex(&g_mmcss_lock);
    break;
  }
  case IOCTL_MMCSS_SET_MULTIMEDIA_MODE: {
    if (!buf || in_len < sizeof(ULONG)) {
      status = STATUS_INFO_LENGTH_MISMATCH;
      break;
    }
    ULONG mode = 0;
    memcpy(&mode, buf, sizeof(mode));
    ExAcquireFastMutex(&g_mmcss_lock);
    h->Mode = mode;
    ExReleaseFastMutex(&g_mmcss_lock);
    break;
  }
  default:
    status = STATUS_INVALID_DEVICE_REQUEST;
    break;
  }

  return complete_irp(irp, status, information);
}

static NTSTATUS NTAPI mmcss_entry(PDRIVER_OBJECT driver,
                                  PUNICODE_STRING registry)
{
  (void)registry;
  driver->MajorFunction[IRP_MJ_CREATE] = mmcss_create;
  driver->MajorFunction[IRP_MJ_CLEANUP] = mmcss_cleanup;
  driver->MajorFunction[IRP_MJ_CLOSE] = mmcss_close;
  driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = mmcss_device_control;

  UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\MMCSS");
  PDEVICE_OBJECT device = nullptr;
  return IoCreateDevice(driver, 0, &name, FILE_DEVICE_UNKNOWN, 0, FALSE,
                        &device);
}

void IoCreateMmcssDevice(void)
{
  ExInitializeFastMutex(&g_mmcss_lock);
  InitializeListHead(&g_mmcss_handles);
  if (!NT_SUCCESS(IoCreateDriver(L"\\Driver\\MMCSS", mmcss_entry, nullptr)))
    KiLogPrintf("mmcss failed to start");
}
