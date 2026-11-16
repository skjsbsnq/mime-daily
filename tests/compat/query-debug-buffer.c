/* Independent x64/x86 query-debug ABI and ownership regression. Link kernel32.lib and ntdll.lib. */
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>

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

NTSYSAPI PRTL_DEBUG_INFORMATION NTAPI RtlCreateQueryDebugBuffer(ULONG maximum_size, BOOLEAN use_event_pair);
NTSYSAPI NTSTATUS NTAPI RtlDestroyQueryDebugBuffer(PRTL_DEBUG_INFORMATION buffer);
NTSYSAPI NTSTATUS NTAPI RtlQueryProcessDebugInformation(ULONG_PTR process_id, ULONG flags,
                                                      PRTL_DEBUG_INFORMATION buffer);

MIME_STATIC_ASSERT(sizeof(RTL_PROCESS_MODULE_INFORMATION) == (sizeof(PVOID) == 4 ? 0x11c : 0x128), "module ABI size");
MIME_STATIC_ASSERT(offsetof(RTL_PROCESS_MODULE_INFORMATION, FullPathName) == (sizeof(PVOID) == 4 ? 0x1c : 0x28),
                   "module path ABI offset");
MIME_STATIC_ASSERT(offsetof(RTL_PROCESS_MODULES, Modules) == (sizeof(PVOID) == 4 ? 4 : 8), "module array ABI offset");
MIME_STATIC_ASSERT(sizeof(RTL_DEBUG_INFORMATION) == (sizeof(PVOID) == 4 ? 0x68 : 0xd0), "debug buffer ABI size");
MIME_STATIC_ASSERT(offsetof(RTL_DEBUG_INFORMATION, Modules) == (sizeof(PVOID) == 4 ? 0x30 : 0x60),
                   "debug module pointer ABI offset");

#define QUERY_MODULES 1u
#define QUERY_NONINVASIVE 0x80000000u

static unsigned failures;
static void out(const char *text)
{
    DWORD length = 0, written;
    while (text[length])
        length++;
    WriteFile(GetStdHandle((DWORD)-11), text, length, &written, nullptr);
}

static void check(BOOL ok, const char *name)
{
    out(ok ? "PASS " : "FAIL ");
    out(name);
    out("\r\n");
    if (!ok)
        failures++;
}

static BOOL equal(const UCHAR *a, const UCHAR *b, SIZE_T size)
{
    for (SIZE_T i = 0; i < size; i++) {
        if (a[i] != b[i])
            return FALSE;
    }
    return TRUE;
}

static BOOL bounded(PRTL_DEBUG_INFORMATION buffer)
{
    if (buffer->ViewBaseClient != buffer || buffer->CommitSize > buffer->ViewSize ||
        buffer->OffsetFree > buffer->CommitSize || buffer->OffsetFree < sizeof(*buffer) || !buffer->Modules)
        return FALSE;
    ULONG_PTR first = (ULONG_PTR)buffer->Modules, base = (ULONG_PTR)buffer;
    SIZE_T prefix = offsetof(RTL_PROCESS_MODULES, Modules);
    if (first < base + sizeof(*buffer) || first - base > buffer->OffsetFree ||
        prefix > buffer->OffsetFree - (first - base) || first % sizeof(PVOID))
        return FALSE;
    SIZE_T available = buffer->OffsetFree - (first - base) - prefix;
    return buffer->Modules->NumberOfModules <= available / sizeof(RTL_PROCESS_MODULE_INFORMATION);
}

static void verify_modules(PRTL_DEBUG_INFORMATION buffer, ULONG_PTR process_id)
{
    ULONG disposition = 0;
    ULONG_PTR cookie = 0;
    NTSTATUS status = LdrLockLoaderLock(0, &disposition, &cookie);
    check(NT_SUCCESS(status), "lock loader for independent module oracle");
    if (!NT_SUCCESS(status))
        return;
    status = RtlQueryProcessDebugInformation(process_id, QUERY_MODULES, buffer);
    check(status == STATUS_SUCCESS, "query real current-process modules");
    BOOL safe = status == STATUS_SUCCESS && bounded(buffer);
    check(safe, "module array is aligned and entirely in committed owned view");
    if (safe) {
        PLIST_ENTRY head = &NtCurrentPeb()->Ldr->InLoadOrderModuleList;
        ULONG count = 0;
        BOOL match = TRUE, executable = FALSE, ntdll = FALSE;
        for (PLIST_ENTRY link = head->Flink; link != head; link = link->Flink, count++) {
            if (count >= buffer->Modules->NumberOfModules) {
                match = FALSE;
                break;
            }
            PLDR_DATA_TABLE_ENTRY entry = CONTAINING_RECORD(link, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
            RTL_PROCESS_MODULE_INFORMATION *module = &buffer->Modules->Modules[count];
            UCHAR path[256];
            ULONG written = 0;
            NTSTATUS converted = RtlUnicodeToMultiByteN((PCHAR)path, sizeof(path) - 1, &written,
                                                       entry->FullDllName.Buffer, entry->FullDllName.Length);
            path[written] = 0;
            USHORT init_order = 0xffff;
            UCHAR basename[256];
            ULONG basename_bytes = 0;
            NTSTATUS base_converted = RtlUnicodeToMultiByteN((PCHAR)basename, sizeof(basename), &basename_bytes,
                                                            entry->BaseDllName.Buffer, entry->BaseDllName.Length);
            USHORT offset = basename_bytes <= written ? (USHORT)(written - basename_bytes) : 0;
            match &= base_converted == STATUS_SUCCESS && basename_bytes <= written;
            ULONG init_index = 0;
            PLIST_ENTRY init_head = &NtCurrentPeb()->Ldr->InInitializationOrderModuleList;
            for (PLIST_ENTRY init = init_head->Flink; init != init_head; init = init->Flink, init_index++) {
                if (init == &entry->InInitializationOrderLinks) {
                    init_order = (USHORT)init_index;
                    break;
                }
            }
            match &= converted == STATUS_SUCCESS && module->ImageBase == entry->DllBase &&
                     module->MappedBase == entry->DllBase && module->Section == nullptr &&
                     module->ImageSize == entry->SizeOfImage && module->Flags == entry->Flags &&
                     module->LoadCount == entry->ObsoleteLoadCount && module->LoadOrderIndex == count &&
                     module->InitOrderIndex == init_order && module->OffsetToFileName == offset &&
                     equal(module->FullPathName, path, written + 1);
            executable |= module->ImageBase == GetModuleHandleW(nullptr);
            ntdll |= module->ImageBase == GetModuleHandleW(L"ntdll.dll");
        }
        match &= count == buffer->Modules->NumberOfModules && count != 0;
        check(match, "module bases sizes flags load/init order and ANSI names match loader");
        check(executable && ntdll, "snapshot contains executable and ntdll");
        check(buffer->TargetProcessId == (HANDLE)process_id && buffer->Flags == QUERY_MODULES &&
                  !buffer->BackTraces && !buffer->Heaps && !buffer->Locks && !buffer->VerifierOptions,
              "result identifies target and never fabricates unrequested data");
    }
    check(LdrUnlockLoaderLock(0, cookie) == STATUS_SUCCESS, "unlock module oracle");
}

static void rejected_queries(PRTL_DEBUG_INFORMATION buffer, ULONG_PTR process_id)
{
    PRTL_PROCESS_MODULES previous = buffer->Modules;
    ULONG previous_flags = buffer->Flags;
    SIZE_T previous_free = buffer->OffsetFree;
    check(RtlQueryProcessDebugInformation(process_id, QUERY_MODULES, nullptr) == STATUS_INVALID_PARAMETER_3,
          "reject null query buffer");
    check(RtlQueryProcessDebugInformation(process_id, QUERY_MODULES, (PRTL_DEBUG_INFORMATION)(ULONG_PTR)1) ==
              STATUS_INVALID_PARAMETER_3,
          "reject foreign pointer without dereferencing it");
    check(RtlQueryProcessDebugInformation(process_id, QUERY_MODULES,
                                         (PRTL_DEBUG_INFORMATION)((PUCHAR)buffer + sizeof(PVOID))) ==
              STATUS_INVALID_PARAMETER_3,
          "reject interior pointer");
    check(RtlQueryProcessDebugInformation(0, QUERY_MODULES, buffer) == STATUS_INVALID_CID, "reject zero process ID");
    check(RtlQueryProcessDebugInformation(process_id + 4, QUERY_MODULES, buffer) == STATUS_NOT_SUPPORTED,
          "remote process query is explicitly unsupported");
#if defined(__x86_64__)
    check(RtlQueryProcessDebugInformation(process_id | ((ULONG_PTR)1 << 32), QUERY_MODULES, buffer) ==
              STATUS_NOT_SUPPORTED,
          "x64 process ID is not truncated to DWORD");
#endif
    check(RtlQueryProcessDebugInformation(process_id, 0x400u, buffer) == STATUS_INVALID_PARAMETER_2,
          "reject unknown flags");
    const ULONG unsupported[] = {2, 4, 8, 0x10, 0x20, 0x40, 0x80, 0x100, 0x200};
    BOOL all = TRUE;
    for (unsigned i = 0; i < sizeof(unsupported) / sizeof(unsupported[0]); i++) {
        all &= RtlQueryProcessDebugInformation(process_id, unsupported[i], buffer) == STATUS_NOT_SUPPORTED;
        all &= RtlQueryProcessDebugInformation(process_id, QUERY_MODULES | unsupported[i], buffer) == STATUS_NOT_SUPPORTED;
    }
    check(all, "unsupported backtrace heap lock cross-bitness verifier and extended queries never succeed empty");
    check(buffer->Modules == previous && buffer->Flags == previous_flags && buffer->OffsetFree == previous_free,
          "rejected query preserves preceding valid snapshot");
}

void mainCRTStartup(void)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    check(ntdll && GetProcAddress(ntdll, "RtlCreateQueryDebugBuffer") &&
              GetProcAddress(ntdll, "RtlDestroyQueryDebugBuffer") &&
              GetProcAddress(ntdll, "RtlQueryProcessDebugInformation"),
          "three undecorated exports resolve as well as static imports");
    PRTL_DEBUG_INFORMATION unsupported = RtlCreateQueryDebugBuffer(0, TRUE);
    check(!unsupported, "event-pair buffers explicitly unsupported");
    if (unsupported)
        RtlDestroyQueryDebugBuffer(unsupported);
    PRTL_DEBUG_INFORMATION tiny = RtlCreateQueryDebugBuffer(sizeof(RTL_DEBUG_INFORMATION) - 1, FALSE);
    check(!tiny, "reject capacity smaller than ABI header");
    if (tiny)
        RtlDestroyQueryDebugBuffer(tiny);
    if (sizeof(PVOID) == 4) {
        tiny = RtlCreateQueryDebugBuffer(0xffffffffu, FALSE);
        check(!tiny, "x86 page-rounding overflow rejected");
        if (tiny)
            RtlDestroyQueryDebugBuffer(tiny);
    }
    check(RtlDestroyQueryDebugBuffer(nullptr) == STATUS_SUCCESS, "null destroy is harmless cleanup");
    check(RtlDestroyQueryDebugBuffer((PRTL_DEBUG_INFORMATION)(ULONG_PTR)1) == STATUS_INVALID_PARAMETER,
          "foreign destroy rejected without dereference");
    ULONG_PTR process_id = GetCurrentProcessId();
    PRTL_DEBUG_INFORMATION buffer = RtlCreateQueryDebugBuffer(0, FALSE);
    check(buffer != nullptr, "allocate default query buffer");
    if (!buffer)
        goto finish;
    check(buffer->ViewBaseClient == buffer && buffer->ViewSize >= 0x400000u &&
              buffer->CommitSize >= sizeof(*buffer) && buffer->CommitSize <= buffer->ViewSize &&
              buffer->OffsetFree == sizeof(*buffer) && !buffer->Modules && !buffer->SectionHandleClient &&
              !buffer->EventPairClient && !buffer->EventPairTarget && !buffer->ViewBaseTarget,
          "initialized header describes real private reservation and no fictional handles");
    verify_modules(buffer, process_id);
    rejected_queries(buffer, process_id);
    check(RtlQueryProcessDebugInformation(process_id, QUERY_MODULES | QUERY_NONINVASIVE, buffer) == STATUS_SUCCESS &&
              bounded(buffer) && buffer->Flags == (QUERY_MODULES | QUERY_NONINVASIVE),
          "noninvasive modifier retains real module snapshot");
    check(RtlQueryProcessDebugInformation(process_id, 0, buffer) == STATUS_SUCCESS && !buffer->Modules &&
              !buffer->Heaps && !buffer->Locks && !buffer->BackTraces && buffer->OffsetFree == sizeof(*buffer),
          "empty request clears prior result without pretending to query anything");

    /* Header mutations must not authorize a write/free outside the actual allocation. */
    SIZE_T original_view = buffer->ViewSize;
    buffer->ViewSize = (SIZE_T)-1;
    buffer->CommitSize = (SIZE_T)-1;
    buffer->OffsetFree = (SIZE_T)-1;
    buffer->Modules = (PRTL_PROCESS_MODULES)(ULONG_PTR)1;
    check(RtlQueryProcessDebugInformation(process_id, QUERY_MODULES, buffer) == STATUS_SUCCESS && bounded(buffer) &&
              buffer->ViewSize == original_view,
          "query uses authoritative capacity rather than writable header");

    PRTL_DEBUG_INFORMATION small = RtlCreateQueryDebugBuffer(4096, FALSE);
    check(small != nullptr, "allocate explicit small capacity");
    if (small) {
        SIZE_T needed = sizeof(*small) + offsetof(RTL_PROCESS_MODULES, Modules);
        if (bounded(buffer))
            needed += (SIZE_T)buffer->Modules->NumberOfModules * sizeof(RTL_PROCESS_MODULE_INFORMATION);
        NTSTATUS status = RtlQueryProcessDebugInformation(process_id, QUERY_MODULES, small);
        if (needed > small->ViewSize)
            check(status == STATUS_BUFFER_TOO_SMALL && !small->Modules && small->OffsetFree == sizeof(*small),
                  "small reservation rejects exhausted snapshot atomically");
        else
            check(status == STATUS_SUCCESS && bounded(small), "snapshot fits small reservation without overflow");
        check(RtlDestroyQueryDebugBuffer(small) == STATUS_SUCCESS, "destroy explicit capacity");
    }
    UCHAR *victim = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    check(victim != nullptr, "allocate independent ownership sentinel");
    if (victim) {
        victim[0] = 0x5a;
        buffer->ViewBaseClient = victim;
        check(RtlDestroyQueryDebugBuffer(buffer) == STATUS_SUCCESS, "destroy ignores forged view pointer");
        MEMORY_BASIC_INFORMATION memory;
        BOOL intact = VirtualQuery(victim, &memory, sizeof(memory)) == sizeof(memory) && memory.State == MEM_COMMIT;
        check(intact && victim[0] == 0x5a, "destroy did not free unrelated allocation");
        VirtualFree(victim, 0, MEM_RELEASE);
    } else {
        check(RtlDestroyQueryDebugBuffer(buffer) == STATUS_SUCCESS, "destroy default buffer");
    }
    MEMORY_BASIC_INFORMATION released;
    check(VirtualQuery(buffer, &released, sizeof(released)) == sizeof(released) && released.State == MEM_FREE,
          "destroy releases owned VM reservation");
    check(RtlDestroyQueryDebugBuffer(buffer) == STATUS_INVALID_PARAMETER, "double destroy rejected");
    check(RtlQueryProcessDebugInformation(process_id, QUERY_MODULES, buffer) == STATUS_INVALID_PARAMETER_3,
          "query after destroy rejected without touching freed memory");
    BOOL reusable = TRUE;
    for (unsigned i = 0; i < 16; i++) {
        PRTL_DEBUG_INFORMATION next = RtlCreateQueryDebugBuffer(0, FALSE);
        if (!next) {
            reusable = FALSE;
            break;
        }
        reusable &= RtlQueryProcessDebugInformation(process_id, QUERY_MODULES, next) == STATUS_SUCCESS && bounded(next);
        reusable &= RtlDestroyQueryDebugBuffer(next) == STATUS_SUCCESS;
    }
    check(reusable, "repeated independent allocation query destroy lifecycle");
finish:
    out(failures ? "QUERY DEBUG BUFFER REGRESSION FAIL\r\n" : "QUERY DEBUG BUFFER REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
