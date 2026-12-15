/*
 * Standalone Mime fixture for x86, x64 and ARM64.
 * Link kernel32.lib, with mainCRTStartup as the entry point.
 */
#include <mime/win32/winbase.h>
#include <mime/ntapi.h>

#define PREFERRED_BASE 0x18000000u
#define TEST_BASE 0x22000000u
#define VIEW_BYTES 0x10000u
#define FIXUP_RVA 0x1000u
#define FIXUP_VALUE 0x1234u
#define TIMEOUT 10000u

#if defined(__aarch64__)
#define TEST_MACHINE IMAGE_FILE_MACHINE_ARM64
#elif defined(__x86_64__)
#define TEST_MACHINE IMAGE_FILE_MACHINE_AMD64
#else
#define TEST_MACHINE IMAGE_FILE_MACHINE_I386
#endif

static typeof(&NtCreateSection) create_section;
static typeof(&NtMapViewOfSection) map_section;
static typeof(&NtMapViewOfSectionEx) map_section_ex;
static typeof(&NtUnmapViewOfSection) unmap_section;
static unsigned failures;

static BOOL check(BOOL ok, const char *label)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, label, lstrlenA(label), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
    return ok;
}

static NTSTATUS map(HANDLE section, HANDLE process, PVOID *base, SIZE_T *size, BOOL extended, ULONG flags)
{
    return extended ? map_section_ex(section, process, base, nullptr, size, flags, PAGE_READONLY, nullptr, 0)
                    : map_section(section, process, base, 0, 0, nullptr, size, ViewUnmap, flags, PAGE_READONLY);
}

static NTSTATUS image_section(HANDLE file, HANDLE *section)
{
    return create_section(section, SECTION_MAP_READ, nullptr, nullptr, PAGE_READONLY, SEC_IMAGE, file);
}

static HANDLE fixture_at(WCHAR path[MAX_PATH], ULONG_PTR preferred_base, BOOL relocatable, ULONG data_rva)
{
    /* Two read-only sections, with a pointer-sized fixup in the relocatable variant. */
    static union {
        ULONG_PTR align;
        BYTE bytes[0x800];
    } fixture;
    BYTE *bytes = fixture.bytes;
    IMAGE_DOS_HEADER *dos = (void *)bytes;
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 0x80;
#ifdef _WIN64
    IMAGE_NT_HEADERS64 *nt = (void *)(bytes + dos->e_lfanew);
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    USHORT type = IMAGE_REL_BASED_DIR64;
#else
    IMAGE_NT_HEADERS32 *nt = (void *)(bytes + dos->e_lfanew);
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    USHORT type = IMAGE_REL_BASED_HIGHLOW;
#endif
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = TEST_MACHINE;
    nt->FileHeader.NumberOfSections = 2;
    nt->FileHeader.SizeOfOptionalHeader = sizeof(nt->OptionalHeader);
    nt->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_DLL;
    if (!relocatable)
        nt->FileHeader.Characteristics |= IMAGE_FILE_RELOCS_STRIPPED;
    nt->OptionalHeader.ImageBase = preferred_base;
    nt->OptionalHeader.SectionAlignment = 0x1000;
    nt->OptionalHeader.FileAlignment = 0x200;
    nt->OptionalHeader.SizeOfImage = data_rva + 0x2000;
    nt->OptionalHeader.SizeOfHeaders = 0x400;
    nt->OptionalHeader.Subsystem = IMAGE_SUBSYSTEM_WINDOWS_CUI;
    nt->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC] =
        relocatable ? (IMAGE_DATA_DIRECTORY){data_rva + 0x1000, 12} : (IMAGE_DATA_DIRECTORY){};

    IMAGE_SECTION_HEADER *sections = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < 2; i++) {
        sections[i].Name[0] = 'a' + i;
        sections[i].Misc.VirtualSize = 0x200;
        sections[i].VirtualAddress = data_rva + i * 0x1000;
        sections[i].SizeOfRawData = 0x200;
        sections[i].PointerToRawData = 0x400 + i * 0x200;
        sections[i].Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
    }
    *(ULONG_PTR *)(bytes + 0x400) = preferred_base + FIXUP_VALUE;
    IMAGE_BASE_RELOCATION *reloc = (void *)(bytes + 0x600);
    reloc->VirtualAddress = data_rva;
    reloc->SizeOfBlock = 12;
    ((USHORT *)(reloc + 1))[0] = type << 12;

    WCHAR temp[MAX_PATH];
    UINT length = GetTempPathW(ARRAYSIZE(temp), temp);
    if (!length || length >= ARRAYSIZE(temp) || !GetTempFileNameW(temp, L"mim", 0, path))
        return INVALID_HANDLE_VALUE;
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    DWORD written;
    if (file != INVALID_HANDLE_VALUE && (!WriteFile(file, bytes, sizeof(fixture.bytes), &written, nullptr) ||
                                         written != sizeof(fixture.bytes))) {
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
    }
    return file;
}

static HANDLE fixture_file(WCHAR path[MAX_PATH], ULONG_PTR preferred_base, BOOL relocatable)
{
    return fixture_at(path, preferred_base, relocatable, FIXUP_RVA);
}

static void partial_image(void)
{
    WCHAR path[MAX_PATH];
    path[0] = 0;
    HANDLE file = fixture_at(path, PREFERRED_BASE, TRUE, VIEW_BYTES);
    if (!check(file != INVALID_HANDLE_VALUE, "create partial image fixture"))
        return;
    HANDLE image = nullptr;
    if (check(NT_SUCCESS(image_section(file, &image)), "create partial image section")) {
        for (unsigned i = 0; i < 4; i++) {
            LARGE_INTEGER off = {.QuadPart = i == 0 ? 0x1000 : i == 1 ? 2 * VIEW_BYTES : VIEW_BYTES};
            PVOID base = (PVOID)(ULONG_PTR)(i == 2 ? PREFERRED_BASE + VIEW_BYTES : TEST_BASE);
            SIZE_T size = 0x1000;
            NTSTATUS st = map_section(image, GetCurrentProcess(), &base, 0, 0, &off, &size, ViewUnmap, 0, PAGE_READONLY);
            if (i == 0)
                check(st == (NTSTATUS)0xc0000220, "reject misaligned image offset");
            else if (i == 1)
                check(st == STATUS_INVALID_VIEW_SIZE, "reject past-end image offset");
            else if (check(st == (i == 2 ? STATUS_SUCCESS : STATUS_IMAGE_NOT_AT_BASE) && size == 0x1000,
                           "honor partial image size and relocation status"))
                check(*(volatile ULONG_PTR *)base == (ULONG_PTR)base - VIEW_BYTES + FIXUP_VALUE,
                      "partial image fixup uses the full image origin");
            if (NT_SUCCESS(st))
                unmap_section(GetCurrentProcess(), base);
        }
        CloseHandle(image);
    }
    CloseHandle(file);
    DeleteFileW(path);
}

/* Inputs must be readable so the fault occurs on copy-out. */
static void copyout_rollback(HANDLE image)
{
    struct {
        PVOID base;
        SIZE_T size;
    } *readonly = VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!check(readonly != nullptr, "allocate output parameters"))
        return;
    readonly->base = (PVOID)(ULONG_PTR)TEST_BASE;
    readonly->size = 0;
    DWORD old;
    if (check(VirtualProtect(readonly, 0x1000, PAGE_READONLY, &old), "make output parameters read-only")) {
        for (unsigned extended = 0; extended < 2; extended++) {
            for (unsigned bad_size = 0; bad_size < 2; bad_size++) {
                PVOID base = readonly->base;
                SIZE_T size = 0;
                NTSTATUS status = map(image, GetCurrentProcess(), bad_size ? &base : &readonly->base,
                                      bad_size ? &readonly->size : &size, extended, 0);
                check(status == STATUS_ACCESS_VIOLATION,
                      bad_size ? "report image view-size copy-out failure" : "report image base copy-out failure");
                MEMORY_BASIC_INFORMATION info;
                check(VirtualQuery(readonly->base, &info, sizeof(info)) && info.State == MEM_FREE,
                      "remove the image after failed copy-out");
                base = readonly->base;
                size = 0;
                status = map(image, GetCurrentProcess(), &base, &size, extended, 0);
                if (check(status == STATUS_IMAGE_NOT_AT_BASE && base == readonly->base && size == 0x3000,
                          "retry succeeds and returns relocated-image status and outputs"))
                    check(*(volatile ULONG_PTR *)((BYTE *)base + FIXUP_RVA) == (ULONG_PTR)base + FIXUP_VALUE,
                          "relocated image contains the expected fixup");
                if (NT_SUCCESS(status))
                    unmap_section(GetCurrentProcess(), base);
            }
        }

        PVOID base = readonly->base;
        NTSTATUS status = map(image, GetCurrentProcess(), &base, nullptr, FALSE, 0);
        check(status == STATUS_IMAGE_NOT_AT_BASE && base == readonly->base,
              "legacy map accepts an omitted view-size output");
        if (NT_SUCCESS(status))
            unmap_section(GetCurrentProcess(), base);

        HANDLE section = nullptr;
        LARGE_INTEGER length = {.QuadPart = VIEW_BYTES};
        status = create_section(&section, SECTION_MAP_READ, nullptr, &length, PAGE_READONLY, SEC_COMMIT, nullptr);
        if (check(NT_SUCCESS(status), "create data section for placeholder rollback")) {
            for (unsigned bad_size = 0; bad_size < 2; bad_size++) {
                PVOID placeholder = VirtualAlloc(readonly->base, VIEW_BYTES, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
                                                  PAGE_NOACCESS);
                if (!check(placeholder == readonly->base, "reserve a placeholder at the requested base")) {
                    if (placeholder)
                        VirtualFree(placeholder, 0, MEM_RELEASE);
                    break;
                }
                PVOID base = placeholder;
                SIZE_T size = VIEW_BYTES;
                status = map(section, GetCurrentProcess(), bad_size ? &base : &readonly->base,
                             bad_size ? &readonly->size : &size, TRUE, MEM_REPLACE_PLACEHOLDER);
                check(status == STATUS_ACCESS_VIOLATION, bad_size ? "report placeholder view-size copy-out failure"
                                                                  : "report placeholder base copy-out failure");
                MEMORY_BASIC_INFORMATION info;
                check(VirtualQuery(placeholder, &info, sizeof(info)) && info.State == MEM_RESERVE &&
                          info.AllocationBase == placeholder && info.RegionSize == VIEW_BYTES,
                      "failed replacement restores the reserved range");
                base = placeholder;
                size = VIEW_BYTES;
                status = map(section, GetCurrentProcess(), &base, &size, TRUE, MEM_REPLACE_PLACEHOLDER);
                check(status == STATUS_SUCCESS && base == placeholder && size == VIEW_BYTES,
                      "retry can replace the restored placeholder");
                if (NT_SUCCESS(status))
                    unmap_section(GetCurrentProcess(), base);
                else if (!NT_SUCCESS(unmap_section(GetCurrentProcess(), placeholder)))
                    VirtualFree(placeholder, 0, MEM_RELEASE);
            }
            CloseHandle(section);
        }
    }
    VirtualFree(readonly, 0, MEM_RELEASE);
}

static void commit_rollback(void)
{
    HANDLE section = nullptr;
    LARGE_INTEGER length = {.QuadPart = VIEW_BYTES};
    if (!check(NT_SUCCESS(create_section(&section, SECTION_MAP_READ, nullptr, &length, PAGE_READONLY,
                                        SEC_RESERVE, nullptr)), "create a pagefile section with reserved pages"))
        return;
    PVOID requested = (PVOID)(ULONG_PTR)TEST_BASE;
    PVOID base = requested;
    SIZE_T size = VIEW_BYTES;
    NTSTATUS status = map_section(section, GetCurrentProcess(), &base, 0, 0x1000, nullptr, &size, ViewUnmap,
                                  0, PAGE_NOACCESS | PAGE_GUARD);
    check(status == STATUS_INVALID_PAGE_PROTECTION, "report failure of the legacy map's initial commit");
    MEMORY_BASIC_INFORMATION info;
    check(VirtualQuery(requested, &info, sizeof(info)) && info.State == MEM_FREE,
          "remove the reserved view after its initial commit fails");
    if (NT_SUCCESS(status))
        unmap_section(GetCurrentProcess(), base);

    base = requested;
    size = VIEW_BYTES;
    status = map_section(section, GetCurrentProcess(), &base, 0, 0x1000, nullptr, &size, ViewUnmap, 0, PAGE_READONLY);
    if (check(NT_SUCCESS(status) && base == requested && size == VIEW_BYTES, "retry mapping with an initial commit"))
        check(VirtualQuery(base, &info, sizeof(info)) && info.State == MEM_COMMIT,
              "retry commits the first page of the reserved view");
    if (NT_SUCCESS(status))
        unmap_section(GetCurrentProcess(), base);

    MEM_ADDRESS_REQUIREMENTS range = {
        .LowestStartingAddress = requested,
        .HighestEndingAddress = (PVOID)(ULONG_PTR)(TEST_BASE + 2 * VIEW_BYTES - 1),
        .Alignment = VIEW_BYTES,
    };
    MEM_EXTENDED_PARAMETER parameter = {.Type = MemExtendedParameterAddressRequirements, .Pointer = &range};
    struct {
        PVOID base;
        ULONG_PTR base_sentinel;
        SIZE_T size;
        SIZE_T size_sentinel;
    } outputs = {.base_sentinel = 0x12345678, .size_sentinel = 0x87654321};
    status = map_section_ex(section, GetCurrentProcess(), &outputs.base, nullptr, &outputs.size,
                            MEM_TOP_DOWN, PAGE_READONLY, &parameter, 1);
    check(NT_SUCCESS(status) && outputs.base == (PVOID)(ULONG_PTR)(TEST_BASE + VIEW_BYTES) &&
              outputs.size == VIEW_BYTES && outputs.base_sentinel == 0x12345678 &&
              outputs.size_sentinel == 0x87654321,
          "extended map honors the address range and writes pointer-sized outputs");
    if (NT_SUCCESS(status))
        unmap_section(GetCurrentProcess(), outputs.base);
    CloseHandle(section);
}

static BOOL spawn_self(PROCESS_INFORMATION *child, PWSTR command, DWORD flags)
{
    WCHAR path[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    return length && length < ARRAYSIZE(path) &&
           CreateProcessW(path, command, nullptr, nullptr, FALSE, flags, nullptr, nullptr, &startup, child);
}

static void close_child(PROCESS_INFORMATION *child)
{
    if (!child->hProcess)
        return;
    if (WaitForSingleObject(child->hProcess, 0) == WAIT_TIMEOUT)
        TerminateProcess(child->hProcess, 1);
    WaitForSingleObject(child->hProcess, TIMEOUT);
    CloseHandle(child->hThread);
    CloseHandle(child->hProcess);
}

#ifndef _WIN64
static void wow64_top_down(HANDLE section, HANDLE target, ULONG_PTR target_limit)
{
    for (unsigned extended = 0; extended < 2; extended++) {
        PVOID base = nullptr;
        SIZE_T size = 0;
        NTSTATUS status = map(section, target, &base, &size, extended, MEM_TOP_DOWN);
        MEMORY_BASIC_INFORMATION info;
        if (target_limit) {
            check(status == STATUS_SUCCESS && size == VIEW_BYTES && (ULONG_PTR)base >= TEST_BASE &&
                      (ULONGLONG)(ULONG_PTR)base + size <= target_limit &&
                      VirtualQueryEx(target, base, &info, sizeof(info)) && info.AllocationBase == base &&
                      info.Type == MEM_MAPPED,
                  "top-down map into an x86 target returns a view below its ceiling");
        } else {
            check(status == STATUS_NO_MEMORY && !base && !size,
                  "top-down map into a native target rejects its high placement");
        }
        if (NT_SUCCESS(status))
            unmap_section(target, base);

        PVOID requested = (PVOID)(ULONG_PTR)TEST_BASE;
        base = requested;
        size = 0;
        status = map(section, target, &base, &size, extended, 0);
        check(status == STATUS_SUCCESS && base == requested && size == VIEW_BYTES &&
                  VirtualQueryEx(target, base, &info, sizeof(info)) && info.AllocationBase == base &&
                  info.Type == MEM_MAPPED,
              "explicit low map succeeds at the requested address in the same target");
        if (NT_SUCCESS(status))
            unmap_section(target, base);
    }
}

static void wow64_fixed_image(ULONG_PTR preferred, ULONG_PTR caller_limit, HANDLE x86_target, HANDLE native_target)
{
    WCHAR path[MAX_PATH];
    path[0] = 0;
    HANDLE file = fixture_file(path, preferred, FALSE);
    if (check(file != INVALID_HANDLE_VALUE, "create a fixed PE32 fixture")) {
        HANDLE image = nullptr;
        if (check(NT_SUCCESS(image_section(file, &image)), "create a section for the fixed PE32 fixture")) {
            HANDLE targets[] = {GetCurrentProcess(), x86_target, native_target};
            for (unsigned i = 0; i < ARRAYSIZE(targets); i++) {
                HANDLE target = targets[i];
                NTSTATUS expected = preferred < caller_limit ? STATUS_SUCCESS :
                                    target == native_target ? STATUS_NO_MEMORY : STATUS_CONFLICTING_ADDRESSES;
                for (unsigned extended = 0; extended < 2; extended++) {
                    PVOID base = nullptr;
                    SIZE_T size = 0;
                    NTSTATUS status = map(image, target, &base, &size, extended, 0);
                    MEMORY_BASIC_INFORMATION info;
                    BOOL queried = VirtualQueryEx(target, (PVOID)preferred, &info, sizeof(info)) != 0;
                    if (expected == STATUS_SUCCESS)
                        check(status == expected && (ULONG_PTR)base == preferred && size == 0x3000 &&
                                  queried && info.AllocationBase == base && info.Type == MEM_IMAGE,
                              "fixed PE32 view maps at its preferred base within the large-address-aware range");
                    else
                        check(status == expected && !base && !size && queried && info.State == MEM_FREE,
                              expected == STATUS_CONFLICTING_ADDRESSES ?
                                  "fixed PE32 above the x86 target ceiling returns conflicting addresses" :
                                  "fixed PE32 above the caller ceiling in a native target returns no memory");
                    if (NT_SUCCESS(status))
                        unmap_section(target, base);
                }
            }
            CloseHandle(image);
        }
        CloseHandle(file);
    }
    if (path[0])
        DeleteFileW(path);
}

static void wow64_placement(void)
{
    USHORT machine;
    if (!check(IsWow64Process2(GetCurrentProcess(), &machine, nullptr) && machine == IMAGE_FILE_MACHINE_I386,
               "run the placement checks as an x86 WoW64 process"))
        return;
    const IMAGE_DOS_HEADER *dos = (const void *)GetModuleHandleW(nullptr);
    const IMAGE_NT_HEADERS32 *nt = (const void *)((const BYTE *)dos + dos->e_lfanew);
    BOOL large = (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
    ULONG_PTR limit = large ? 0xFFFF0000u : 0x7FFF0000u;
    check(TRUE, large ? "large-address-aware x86 placement" : "standard x86 placement");

    WCHAR path[MAX_PATH];
    const WCHAR suffix[] = L"\\Sysnative\\cmd.exe";
    UINT length = GetSystemWindowsDirectoryW(path, ARRAYSIZE(path));
    if (!check(length && length + ARRAYSIZE(suffix) <= ARRAYSIZE(path), "find the native target executable"))
        return;
    lstrcpyW(path + length, suffix);

    PROCESS_INFORMATION x86 = {}, native = {};
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    if (check(spawn_self(&x86, nullptr, CREATE_SUSPENDED), "start a suspended x86 placement target") &&
        check(CreateProcessW(path, nullptr, nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr,
                             &startup, &native), "start a suspended native placement target") &&
        check(IsWow64Process2(native.hProcess, &machine, nullptr) && machine == IMAGE_FILE_MACHINE_UNKNOWN,
              "verify that the remote native target is not running under WoW64")) {
        HANDLE section = nullptr;
        LARGE_INTEGER bytes = {.QuadPart = VIEW_BYTES};
        if (check(NT_SUCCESS(create_section(&section, SECTION_MAP_READ, nullptr, &bytes, PAGE_READONLY,
                                            SEC_COMMIT, nullptr)), "create the data section for top-down placement")) {
            wow64_top_down(section, GetCurrentProcess(), limit);
            wow64_top_down(section, x86.hProcess, limit);
            wow64_top_down(section, native.hProcess, 0);
            CloseHandle(section);
        }
        /* The first base is available only to large-address-aware callers. The second exceeds both limits. */
        wow64_fixed_image(0x90000000u, limit, x86.hProcess, native.hProcess);
        wow64_fixed_image(0xFFFF0000u, limit, x86.hProcess, native.hProcess);
    }
    close_child(&native);
    close_child(&x86);
}
#endif

struct MapThread {
    HANDLE section, target, ready, start;
    PVOID base;
    SIZE_T size;
    NTSTATUS status;
};

static DWORD WINAPI relocated_map(PVOID argument)
{
    struct MapThread *work = argument;
    if (!SetEvent(work->ready) || WaitForSingleObject(work->start, TIMEOUT) != WAIT_OBJECT_0)
        return 1;
    work->status = map(work->section, work->target, &work->base, &work->size, TRUE, 0);
    return 0;
}

static void concurrent_relocations(HANDLE image)
{
    HANDLE start = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!check(start != nullptr, "create concurrent relocation gate"))
        return;
    PROCESS_INFORMATION children[2] = {};
    struct MapThread work[2] = {};
    HANDLE threads[2] = {};
    for (unsigned i = 0; i < ARRAYSIZE(children); i++) {
        if (!check(spawn_self(&children[i], nullptr, CREATE_SUSPENDED), "start a suspended relocation target"))
            break;
        work[i].section = image;
        work[i].target = children[i].hProcess;
        work[i].start = start;
        work[i].base = (PVOID)(ULONG_PTR)(TEST_BASE + i * VIEW_BYTES);
        work[i].ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!check(work[i].ready != nullptr, "create mapper readiness event"))
            break;
        threads[i] = CreateThread(nullptr, 0, relocated_map, &work[i], 0, nullptr);
        check(threads[i] != nullptr, "start a mapper for the shared section");
    }
    for (unsigned i = 0; i < ARRAYSIZE(threads); i++)
        if (threads[i])
            check(WaitForSingleObject(work[i].ready, TIMEOUT) == WAIT_OBJECT_0, "mapper reaches the relocation gate");
    SetEvent(start);
    for (unsigned i = 0; i < ARRAYSIZE(threads); i++) {
        if (!threads[i])
            continue;
        DWORD code;
        if (!check(WaitForSingleObject(threads[i], TIMEOUT) == WAIT_OBJECT_0, "join the concurrent mapper"))
            ExitProcess(1);
        check(GetExitCodeThread(threads[i], &code) && code == 0 && work[i].status == STATUS_IMAGE_NOT_AT_BASE &&
                  work[i].base == (PVOID)(ULONG_PTR)(TEST_BASE + i * VIEW_BYTES) && work[i].size == 0x3000,
              "each process maps the image at its requested relocation base");
        CloseHandle(threads[i]);
    }
    /* Touch both views only after both maps have returned. */
    for (unsigned i = 0; i < ARRAYSIZE(children); i++) {
        if (work[i].status == STATUS_IMAGE_NOT_AT_BASE) {
            ULONG_PTR fixup;
            SIZE_T copied;
            check(ReadProcessMemory(children[i].hProcess, (BYTE *)work[i].base + FIXUP_RVA, &fixup,
                                    sizeof(fixup), &copied) &&
                      copied == sizeof(fixup) && fixup == (ULONG_PTR)work[i].base + FIXUP_VALUE,
                  "remote first touch uses the relocation delta for this view");
        }
        close_child(&children[i]);
        if (work[i].ready)
            CloseHandle(work[i].ready);
    }
    CloseHandle(start);
}

static BOOL enable_signature_policy(void)
{
    DWORD flags = 1;
    return SetProcessMitigationPolicy(ProcessSignaturePolicy, &flags, sizeof(flags));
}

static const WCHAR policy_command[] = L"mime-section-policy-";
enum { Ready, Start, Active, Stop, EventCount };

static HANDLE policy_event(PCWSTR command, unsigned which, BOOL create)
{
    WCHAR name[64];
    lstrcpyW(name, L"Local\\");
    lstrcatW(name, command);
    unsigned length = lstrlenW(name);
    name[length] = L'0' + which;
    name[length + 1] = 0;
    return create ? CreateEventW(nullptr, TRUE, FALSE, name) : OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
}

static void policy_child(PCWSTR command)
{
    HANDLE events[EventCount];
    for (unsigned i = 0; i < EventCount; i++) {
        events[i] = policy_event(command, i, FALSE);
        if (!events[i])
            ExitProcess(1);
    }
    if (!SetEvent(events[Ready]) || WaitForSingleObject(events[Start], TIMEOUT) != WAIT_OBJECT_0 ||
        !enable_signature_policy() || !SetEvent(events[Active]))
        ExitProcess(1);
    ExitProcess(WaitForSingleObject(events[Stop], TIMEOUT) != WAIT_OBJECT_0);
}

static void remote_policy(HANDLE image)
{
    WCHAR command[ARRAYSIZE(policy_command) + 8];
    lstrcpyW(command, policy_command);
    DWORD pid = GetCurrentProcessId();
    for (unsigned i = 0; i < 8; i++)
        command[ARRAYSIZE(policy_command) - 1 + i] = L"0123456789abcdef"[(pid >> (4 * i)) & 0xF];
    command[ARRAYSIZE(command) - 1] = 0;

    HANDLE events[EventCount] = {};
    PROCESS_INFORMATION child = {};
    for (unsigned i = 0; i < EventCount; i++) {
        events[i] = policy_event(command, i, TRUE);
        if (!check(events[i] != nullptr, "create policy race event"))
            goto done;
    }
    if (!check(spawn_self(&child, command, 0), "start the runtime policy target") ||
        !check(WaitForSingleObject(events[Ready], TIMEOUT) == WAIT_OBJECT_0, "wait for target at activation gate"))
        goto done;

    PVOID prior = (PVOID)(ULONG_PTR)TEST_BASE;
    SIZE_T size = 0;
    if (!check(NT_SUCCESS(map(image, child.hProcess, &prior, nullptr, FALSE, 0)) &&
                   prior == (PVOID)(ULONG_PTR)TEST_BASE,
               "legacy map into target accepts an omitted view size"))
        goto done;

    BOOL valid = TRUE;
    ULONGLONG started = GetTickCount64();
    SetEvent(events[Start]);
    for (unsigned i = 0; GetTickCount64() - started < TIMEOUT; i++) {
        BOOL active = WaitForSingleObject(events[Active], 0) == WAIT_OBJECT_0;
        PVOID base = (PVOID)(ULONG_PTR)(TEST_BASE + VIEW_BYTES);
        size = 0;
        NTSTATUS status = map(image, child.hProcess, &base, &size, i & 1, 0);
        valid &= status == STATUS_INVALID_IMAGE_HASH || (!active && NT_SUCCESS(status));
        if (NT_SUCCESS(status))
            valid &= NT_SUCCESS(unmap_section(child.hProcess, base));
        if (active || !valid)
            break;
        Sleep(0);
    }
    check(valid, "remote maps racing activation succeed only before confirmed activation");
    if (check(WaitForSingleObject(events[Active], TIMEOUT) == WAIT_OBJECT_0, "target activates runtime policy")) {
        ULONG_PTR fixup;
        SIZE_T copied;
        check(ReadProcessMemory(child.hProcess, (BYTE *)prior + FIXUP_RVA, &fixup, sizeof(fixup), &copied) &&
                  copied == sizeof(fixup) && fixup == (ULONG_PTR)prior + FIXUP_VALUE,
              "the view mapped before activation still works");
        for (unsigned extended = 0; extended < 2; extended++) {
            PVOID base = (PVOID)(ULONG_PTR)(TEST_BASE + VIEW_BYTES);
            size = 0;
            check(map(image, child.hProcess, &base, &size, extended, 0) == STATUS_INVALID_IMAGE_HASH && size == 0,
                  "both map syscalls enforce the remote target policy on an existing section handle");
            MEMORY_BASIC_INFORMATION info;
            check(VirtualQueryEx(child.hProcess, base, &info, sizeof(info)) && info.State == MEM_FREE,
                  "a denied remote mapping leaves the address free");
        }
    }

done:
    if (events[Stop])
        SetEvent(events[Stop]);
    if (child.hProcess)
        WaitForSingleObject(child.hProcess, TIMEOUT);
    close_child(&child);
    for (unsigned i = 0; i < EventCount; i++)
        if (events[i])
            CloseHandle(events[i]);
}

static void disk_image_errors(void)
{
    WCHAR temp[MAX_PATH], path[MAX_PATH];
    UINT length = GetTempPathW(ARRAYSIZE(temp), temp);
    if (!check(length && length < ARRAYSIZE(temp) && GetTempFileNameW(temp, L"mim", 0, path),
               "create an empty disk file"))
        return;
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (check(file != INVALID_HANDLE_VALUE, "open the disk file for section error checks")) {
        HANDLE section = nullptr;
        check(image_section(file, &section) == STATUS_INVALID_FILE_FOR_SECTION && !section,
              "preserve the empty-file error under the ROM-only policy");
        if (section)
            CloseHandle(section);

        static const char text[] = "ordinary text file";
        DWORD written;
        if (check(WriteFile(file, text, sizeof(text), &written, nullptr) && written == sizeof(text),
                  "write a plain-text disk file")) {
            section = nullptr;
            check(image_section(file, &section) == STATUS_INVALID_IMAGE_NOT_MZ && !section,
                  "preserve the non-PE error under the ROM-only policy");
            if (section)
                CloseHandle(section);
        }
        IMAGE_DOS_HEADER dos = {.e_magic = IMAGE_DOS_SIGNATURE, .e_lfanew = sizeof(dos)};
        if (check(SetFilePointerEx(file, (LARGE_INTEGER){0}, nullptr, FILE_BEGIN) &&
                  WriteFile(file, &dos, sizeof(dos), &written, nullptr) && written == sizeof(dos),
                  "write a DOS header with no PE header")) {
            section = nullptr;
            check(image_section(file, &section) == STATUS_INVALID_IMAGE_FORMAT && !section,
                  "preserve the truncated PE error under the ROM-only policy");
            if (section)
                CloseHandle(section);
        }
        CloseHandle(file);
    }
    DeleteFileW(path);
}

static void rom_policy(void)
{
    WCHAR path[MAX_PATH];
    USHORT process_machine, native_machine;
    if (!check(IsWow64Process2(GetCurrentProcess(), &process_machine, &native_machine), "identify the native machine"))
        return;
    PCWSTR suffix = L"\\System32\\version.dll";
    if (TEST_MACHINE == IMAGE_FILE_MACHINE_AMD64 && native_machine == IMAGE_FILE_MACHINE_ARM64)
        suffix = L"\\SysX64\\version.dll";
    else if (TEST_MACHINE == IMAGE_FILE_MACHINE_I386)
        suffix = L"\\SysWOW64\\version.dll";
    UINT length = GetSystemWindowsDirectoryW(path, ARRAYSIZE(path));
    if (!check(length && length + lstrlenW(suffix) < ARRAYSIZE(path), "find the matching ROM DLL path"))
        return;
    lstrcpyW(path + length, suffix);

    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (check(file != INVALID_HANDLE_VALUE, "open the ROM DLL for the process architecture")) {
        HANDLE section = nullptr;
        if (check(NT_SUCCESS(image_section(file, &section)), "create ROM image section after activation")) {
            for (unsigned extended = 0; extended < 2; extended++) {
                PVOID base = nullptr;
                SIZE_T size = 0;
                NTSTATUS status = map(section, GetCurrentProcess(), &base, &size, extended, 0);
                if (check(NT_SUCCESS(status) && base, "map ROM image after activation")) {
                    const IMAGE_DOS_HEADER *dos = base;
                    const IMAGE_NT_HEADERS64 *nt = (const void *)((BYTE *)base + dos->e_lfanew);
                    check(nt->FileHeader.Machine == TEST_MACHINE, "mapped ROM image matches the fixture machine");
                    unmap_section(GetCurrentProcess(), base);
                }
            }
            CloseHandle(section);
        }
        CloseHandle(file);
    }
    HMODULE module = LoadLibraryW(path);
    check(module && GetProcAddress(module, "GetFileVersionInfoW"), "load the same ROM DLL after activation");
    if (module)
        FreeLibrary(module);
}

void mainCRTStartup(void)
{
    PCWSTR command = GetCommandLineW();
    if (lstrlenW(command) == ARRAYSIZE(policy_command) - 1 + 8) {
        unsigned i = 0;
        while (i < ARRAYSIZE(policy_command) - 1 && command[i] == policy_command[i])
            i++;
        if (i == ARRAYSIZE(policy_command) - 1)
            policy_child(command);
    }
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    create_section = (typeof(create_section))GetProcAddress(nt, "NtCreateSection");
    map_section = (typeof(map_section))GetProcAddress(nt, "NtMapViewOfSection");
    map_section_ex = (typeof(map_section_ex))GetProcAddress(nt, "NtMapViewOfSectionEx");
    unmap_section = (typeof(unmap_section))GetProcAddress(nt, "NtUnmapViewOfSection");
    if (!check(create_section && map_section && map_section_ex && unmap_section, "resolve section APIs"))
        ExitProcess(1);

#ifndef _WIN64
    wow64_placement();
#endif
    partial_image();
    WCHAR path[MAX_PATH];
    path[0] = 0;
    HANDLE file = fixture_file(path, PREFERRED_BASE, TRUE);
    if (check(file != INVALID_HANDLE_VALUE, "create a relocatable disk PE fixture")) {
        HANDLE image = nullptr;
        if (check(NT_SUCCESS(image_section(file, &image)), "create a disk image section before activation")) {
            concurrent_relocations(image);
            copyout_rollback(image);
            commit_rollback();
            remote_policy(image);
            CloseHandle(image);
        }
        if (check(enable_signature_policy(), "activate the local runtime signature policy")) {
            HANDLE rejected = nullptr;
            check(image_section(file, &rejected) == STATUS_INVALID_IMAGE_HASH && !rejected,
                  "reject a new disk image section under the ROM-only policy");
            if (rejected)
                CloseHandle(rejected);
            check(image_section(nullptr, &rejected) == STATUS_INVALID_FILE_FOR_SECTION,
                  "preserve the missing-file error under the ROM-only policy");
            disk_image_errors();
            rom_policy();
        }
        CloseHandle(file);
    }
    if (path[0])
        DeleteFileW(path);
    if (!failures)
        check(TRUE, "REGRESSION PASS section-image-mapping");
    ExitProcess(failures != 0);
}
