/* Query-debug buffers: owned VM storage and a locked current-process module snapshot.
 * Remote views/event pairs and heap, lock, backtrace and verifier queries are not implemented.
 */
#include "ntdll_private.h"

/* Keep the native ABI here; the public header only needs a forward declaration and the three prototypes. */
typedef struct _RTL_PROCESS_MODULE_INFORMATION {
    HANDLE Section;
    PVOID MappedBase;
    PVOID ImageBase;
    ULONG ImageSize;
    ULONG Flags;
    USHORT LoadOrderIndex;
    USHORT InitOrderIndex;
    USHORT LoadCount;
    USHORT OffsetToFileName;
    UCHAR FullPathName[256];
} RTL_PROCESS_MODULE_INFORMATION;

typedef struct _RTL_PROCESS_MODULES {
    ULONG NumberOfModules;
    RTL_PROCESS_MODULE_INFORMATION Modules[1];
} RTL_PROCESS_MODULES, *PRTL_PROCESS_MODULES;

typedef struct _RTL_DEBUG_INFORMATION {
    HANDLE SectionHandleClient;
    PVOID ViewBaseClient;
    PVOID ViewBaseTarget;
    ULONG_PTR ViewBaseDelta;
    HANDLE EventPairClient;
    HANDLE EventPairTarget;
    HANDLE TargetProcessId;
    HANDLE TargetThreadHandle;
    ULONG Flags;
    SIZE_T OffsetFree;
    SIZE_T CommitSize;
    SIZE_T ViewSize;
    union {
        PRTL_PROCESS_MODULES Modules;
        PVOID ModulesEx;
    };
    PVOID BackTraces;
    PVOID Heaps;
    PVOID Locks;
    PVOID SpecificHeap;
    HANDLE TargetProcessHandle;
    PVOID VerifierOptions;
    PVOID ProcessHeap;
    HANDLE CriticalSectionHandle;
    HANDLE CriticalSectionOwnerThread;
    PVOID Reserved[4];
} RTL_DEBUG_INFORMATION, *PRTL_DEBUG_INFORMATION;

MIME_STATIC_ASSERT(sizeof(RTL_PROCESS_MODULE_INFORMATION) == (sizeof(PVOID) == 4 ? 0x11c : 0x128),
                   "RTL_PROCESS_MODULE_INFORMATION size");
MIME_STATIC_ASSERT(offsetof(RTL_PROCESS_MODULE_INFORMATION, FullPathName) == (sizeof(PVOID) == 4 ? 0x1c : 0x28),
                   "RTL_PROCESS_MODULE_INFORMATION path");
MIME_STATIC_ASSERT(offsetof(RTL_PROCESS_MODULES, Modules) == (sizeof(PVOID) == 4 ? 4 : 8),
                   "RTL_PROCESS_MODULES alignment");
MIME_STATIC_ASSERT(sizeof(RTL_DEBUG_INFORMATION) == (sizeof(PVOID) == 4 ? 0x68 : 0xd0),
                   "RTL_DEBUG_INFORMATION size");
MIME_STATIC_ASSERT(offsetof(RTL_DEBUG_INFORMATION, Flags) == (sizeof(PVOID) == 4 ? 0x20 : 0x40),
                   "RTL_DEBUG_INFORMATION flags");
MIME_STATIC_ASSERT(offsetof(RTL_DEBUG_INFORMATION, Modules) == (sizeof(PVOID) == 4 ? 0x30 : 0x60),
                   "RTL_DEBUG_INFORMATION modules");

#define QDBG_MODULES 0x00000001u
#define QDBG_NONINVASIVE 0x80000000u
/* MODULES, BACKTRACES, HEAP_SUMMARY/TAGS/ENTRIES, LOCKS, MODULES32,
 * VERIFIER_OPTIONS, MODULESEX and HEAP_SEGMENTS. Only MODULES is supported. */
#define QDBG_KNOWN_FLAGS (0x000003ffu | QDBG_NONINVASIVE)
#define QDBG_DEFAULT_SIZE 0x00400000u

NTSTATUS NTAPI RtlUnicodeToMultiByteSize(PULONG size, PCWCH source, ULONG source_bytes);

/* The caller can write the ABI header. Never use its sizes/pointers to select an allocation to free or overwrite.
 * The registry also rejects foreign/interior pointers and repeated destroys without dereferencing them. */
typedef struct QUERY_DEBUG_BUFFER {
    LIST_ENTRY Links;
    PRTL_DEBUG_INFORMATION Buffer;
    SIZE_T ViewSize;
    SIZE_T CommitSize;
} QUERY_DEBUG_BUFFER;

static LIST_ENTRY g_query_buffers = {&g_query_buffers, &g_query_buffers};
static RTL_SRWLOCK g_query_buffers_lock;

static QUERY_DEBUG_BUFFER *find_buffer(PRTL_DEBUG_INFORMATION buffer)
{
    for (PLIST_ENTRY link = g_query_buffers.Flink; link != &g_query_buffers; link = link->Flink) {
        QUERY_DEBUG_BUFFER *state = CONTAINING_RECORD(link, QUERY_DEBUG_BUFFER, Links);
        if (state->Buffer == buffer)
            return state;
    }
    return nullptr;
}

NTDLL_EXPORT PRTL_DEBUG_INFORMATION NTAPI RtlCreateQueryDebugBuffer(ULONG maximum_size, BOOLEAN use_event_pair)
{
    if (use_event_pair)
        return nullptr;
    SIZE_T capacity = maximum_size ? maximum_size : QDBG_DEFAULT_SIZE;
    if (capacity < sizeof(RTL_DEBUG_INFORMATION) || capacity > (SIZE_T)-1 - 0xfff)
        return nullptr;
    PVOID heap = NtCurrentPeb()->ProcessHeap;
    QUERY_DEBUG_BUFFER *state = RtlAllocateHeap(heap, HEAP_ZERO_MEMORY, sizeof(*state));
    if (!state)
        return nullptr;
    PVOID base = nullptr;
    NTSTATUS status = NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &capacity, MEM_RESERVE, PAGE_READWRITE);
    if (!NT_SUCCESS(status)) {
        RtlFreeHeap(heap, 0, state);
        return nullptr;
    }
    SIZE_T committed = sizeof(RTL_DEBUG_INFORMATION);
    PVOID commit_base = base;
    status = NtAllocateVirtualMemory(NtCurrentProcess(), &commit_base, 0, &committed, MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(status)) {
        SIZE_T release_size = 0;
        NtFreeVirtualMemory(NtCurrentProcess(), &base, &release_size, MEM_RELEASE);
        RtlFreeHeap(heap, 0, state);
        return nullptr;
    }
    state->Buffer = base;
    state->ViewSize = capacity;
    state->CommitSize = committed;
    PRTL_DEBUG_INFORMATION buffer = base;
    memset(buffer, 0, sizeof(*buffer));
    /* This is a private current-process view, not a simulated section or remote mapping. */
    buffer->ViewBaseClient = base;
    buffer->OffsetFree = sizeof(*buffer);
    buffer->CommitSize = committed;
    buffer->ViewSize = capacity;
    RtlAcquireSRWLockExclusive(&g_query_buffers_lock);
    InsertTailList(&g_query_buffers, &state->Links);
    RtlReleaseSRWLockExclusive(&g_query_buffers_lock);
    return buffer;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlDestroyQueryDebugBuffer(PRTL_DEBUG_INFORMATION buffer)
{
    if (!buffer)
        return STATUS_SUCCESS;
    RtlAcquireSRWLockExclusive(&g_query_buffers_lock);
    QUERY_DEBUG_BUFFER *state = find_buffer(buffer);
    if (!state) {
        RtlReleaseSRWLockExclusive(&g_query_buffers_lock);
        return STATUS_INVALID_PARAMETER;
    }
    PVOID base = state->Buffer;
    SIZE_T size = 0;
    NTSTATUS status = NtFreeVirtualMemory(NtCurrentProcess(), &base, &size, MEM_RELEASE);
    if (NT_SUCCESS(status))
        RemoveEntryList(&state->Links);
    RtlReleaseSRWLockExclusive(&g_query_buffers_lock);
    if (NT_SUCCESS(status))
        RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, state);
    return status;
}

/* Caller holds the loader lock: the count, paths and load/init order all belong to the same snapshot. */
static NTSTATUS snapshot_modules(QUERY_DEBUG_BUFFER *state, PRTL_PROCESS_MODULES *result, SIZE_T *result_size)
{
    PPEB_LDR_DATA ldr = NtCurrentPeb()->Ldr;
    if (!ldr || !ldr->Initialized)
        return STATUS_NOT_SUPPORTED;
    ULONG count = 0;
    PLIST_ENTRY head = &ldr->InLoadOrderModuleList;
    for (PLIST_ENTRY link = head->Flink; link != head; link = link->Flink) {
        if (count == 0x10000u)
            return STATUS_INTEGER_OVERFLOW; /* LoadOrderIndex is a USHORT. */
        count++;
    }
    SIZE_T prefix = offsetof(RTL_PROCESS_MODULES, Modules);
    if (count > ((SIZE_T)-1 - prefix) / sizeof(RTL_PROCESS_MODULE_INFORMATION))
        return STATUS_INTEGER_OVERFLOW;
    SIZE_T bytes = prefix + (SIZE_T)count * sizeof(RTL_PROCESS_MODULE_INFORMATION);
    if (bytes > state->ViewSize - sizeof(RTL_DEBUG_INFORMATION))
        return STATUS_BUFFER_TOO_SMALL;
    PRTL_PROCESS_MODULES modules = RtlAllocateHeap(NtCurrentPeb()->ProcessHeap, HEAP_ZERO_MEMORY, bytes);
    if (!modules)
        return STATUS_NO_MEMORY;
    modules->NumberOfModules = count;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG index = 0;
    for (PLIST_ENTRY link = head->Flink; link != head; link = link->Flink, index++) {
        PLDR_DATA_TABLE_ENTRY entry = CONTAINING_RECORD(link, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        RTL_PROCESS_MODULE_INFORMATION *module = &modules->Modules[index];
        module->MappedBase = entry->DllBase;
        module->ImageBase = entry->DllBase;
        module->ImageSize = entry->SizeOfImage;
        module->Flags = entry->Flags;
        module->LoadOrderIndex = (USHORT)index;
        module->InitOrderIndex = 0xffff;
        module->LoadCount = entry->ObsoleteLoadCount;
        UNICODE_STRING *name = &entry->FullDllName;
        if ((name->Length & 1) || (name->Length && !name->Buffer)) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        ULONG path_bytes = 0, written = 0;
        status = RtlUnicodeToMultiByteSize(&path_bytes, name->Buffer, name->Length);
        if (!NT_SUCCESS(status))
            break;
        if (path_bytes >= sizeof(module->FullPathName)) {
            status = STATUS_NAME_TOO_LONG; /* Do not publish a silently truncated module identity. */
            break;
        }
        status = RtlUnicodeToMultiByteN((PCHAR)module->FullPathName, sizeof(module->FullPathName) - 1,
                                       &written, name->Buffer, name->Length);
        if (!NT_SUCCESS(status))
            break;
        module->FullPathName[written] = 0;
        /* Locate separators before conversion: a DBCS trail byte can itself be 0x5c. */
        ULONG prefix_units = 0, prefix_bytes = 0;
        for (ULONG i = 0; i < name->Length / sizeof(WCHAR); i++) {
            if (name->Buffer[i] == '\\' || name->Buffer[i] == '/')
                prefix_units = i + 1;
        }
        status = RtlUnicodeToMultiByteSize(&prefix_bytes, name->Buffer, prefix_units * sizeof(WCHAR));
        if (!NT_SUCCESS(status))
            break;
        if (prefix_bytes > written) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        module->OffsetToFileName = (USHORT)prefix_bytes;
        ULONG init_index = 0;
        PLIST_ENTRY init_head = &ldr->InInitializationOrderModuleList;
        for (PLIST_ENTRY init = init_head->Flink; init != init_head; init = init->Flink, init_index++) {
            if (init == &entry->InInitializationOrderLinks) {
                if (init_index > 0xffffu) {
                    status = STATUS_INTEGER_OVERFLOW;
                    break;
                }
                module->InitOrderIndex = (USHORT)init_index;
                break;
            }
        }
        if (!NT_SUCCESS(status))
            break;
    }
    if (!NT_SUCCESS(status)) {
        RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, modules);
        return status;
    }
    *result = modules;
    *result_size = bytes;
    return STATUS_SUCCESS;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlQueryProcessDebugInformation(ULONG_PTR process_id, ULONG flags,
                                                          PRTL_DEBUG_INFORMATION buffer)
{
    if (!buffer)
        return STATUS_INVALID_PARAMETER_3;
    if (flags & ~QDBG_KNOWN_FLAGS)
        return STATUS_INVALID_PARAMETER_2;
    if (!process_id)
        return STATUS_INVALID_CID;
    if (process_id != (ULONG_PTR)NtCurrentTeb()->ClientId.UniqueProcess)
        return STATUS_NOT_SUPPORTED;
    if (flags & ~(QDBG_MODULES | QDBG_NONINVASIVE))
        return STATUS_NOT_SUPPORTED;

    /* Loader before buffer lock: a DLL initialization callback can itself query/create/destroy buffers. */
    BOOLEAN query_modules = (flags & QDBG_MODULES) != 0;
    NTSTATUS status = STATUS_SUCCESS;
    if (query_modules) {
        status = RtlEnterCriticalSection(&LdrpLoaderLock);
        if (!NT_SUCCESS(status))
            return status;
    }
    RtlAcquireSRWLockExclusive(&g_query_buffers_lock);
    QUERY_DEBUG_BUFFER *state = find_buffer(buffer);
    PRTL_PROCESS_MODULES modules = nullptr;
    SIZE_T bytes = 0;
    if (!state) {
        status = STATUS_INVALID_PARAMETER_3;
        goto done;
    }
    if (query_modules) {
        status = snapshot_modules(state, &modules, &bytes);
        if (!NT_SUCCESS(status))
            goto done;
    }
    SIZE_T needed = sizeof(*buffer) + bytes;
    if (needed > state->CommitSize) {
        PVOID base = (PUCHAR)buffer + state->CommitSize;
        SIZE_T extra = needed - state->CommitSize;
        status = NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &extra, MEM_COMMIT, PAGE_READWRITE);
        if (!NT_SUCCESS(status))
            goto done;
        state->CommitSize += extra;
    }
    /* Publish only after conversion and commitment succeed. Failures preserve the preceding snapshot. */
    buffer->ViewBaseClient = buffer;
    buffer->ViewBaseTarget = nullptr;
    buffer->ViewBaseDelta = 0;
    buffer->TargetProcessId = (HANDLE)process_id;
    buffer->Flags = flags;
    buffer->OffsetFree = needed;
    buffer->CommitSize = state->CommitSize;
    buffer->ViewSize = state->ViewSize;
    buffer->Modules = modules ? (PRTL_PROCESS_MODULES)((PUCHAR)buffer + sizeof(*buffer)) : nullptr;
    buffer->BackTraces = nullptr;
    buffer->Heaps = nullptr;
    buffer->Locks = nullptr;
    buffer->VerifierOptions = nullptr;
    if (modules)
        memcpy(buffer->Modules, modules, bytes);

done:
    if (modules)
        RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, modules);
    RtlReleaseSRWLockExclusive(&g_query_buffers_lock);
    if (query_modules)
        RtlLeaveCriticalSection(&LdrpLoaderLock);
    return status;
}
