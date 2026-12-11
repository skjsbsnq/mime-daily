#include <mime/win32/winbase.h>

#define FIXTURE_VALUE 0x51444C4Cu

#ifdef COMPAT_UNSIGNED_DLL

__declspec(dllexport) DWORD QuarkSignatureFixture(void)
{
    return FIXTURE_VALUE;
}

#else

#include <mime/ntapi.h>

enum {
    MICROSOFT_SIGNED_ONLY = 1,
    STORE_SIGNED_ONLY = 2,
    MITIGATION_OPT_IN = 4,
    AUDIT_MICROSOFT_SIGNED_ONLY = 8,
    AUDIT_STORE_SIGNED_ONLY = 16,
};

static unsigned failures;

static BOOL check(BOOL ok, const char *message)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written;
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(output, message, lstrlenA(message), &written, nullptr);
    WriteFile(output, "\r\n", 2, &written, nullptr);
    failures += !ok;
    return ok;
}

static void file_lock(void)
{
    WCHAR directory[MAX_PATH], path[MAX_PATH];
    DWORD length = GetTempPathW(MAX_PATH, directory);
    BOOL created = length && length < MAX_PATH && GetTempFileNameW(directory, L"mlk", 0, path);
    check(created, "create a temporary lock file");
    if (!created)
        return;

    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(file != INVALID_HANDLE_VALUE, "open the lock file");
    if (file != INVALID_HANDLE_VALUE) {
        OVERLAPPED range = {};
        DWORD flags = LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY;
        DWORD whole_file = ~(DWORD)0;
        BOOL locked = LockFileEx(file, flags, 0, whole_file, whole_file, &range);
        check(locked, "LockFileEx accepts an all-bits-set length on an empty file");
        if (locked)
            check(UnlockFileEx(file, 0, whole_file, whole_file, &range), "UnlockFileEx releases the full range");
        range.Offset = 2;
        check(!LockFileEx(file, flags, 0, whole_file, whole_file, &range), "LockFileEx rejects a wrapping range");
        CloseHandle(file);
    }
    DeleteFileW(path);
}

static void mitigation_options(void)
{
    ULONG64 mask[2] = {};
    check(GetProcessMitigationPolicy(GetCurrentProcess(), ProcessMitigationOptionsMask, mask, sizeof(mask)),
          "query optional process creation mitigations");
    check(!(mask[0] & (3ull << 40)) && !(mask[1] & (3ull << 8)),
          "CFG and strict CFG are absent from the creation mask");
    check(!(mask[0] & (3ull << 44)), "binary signature policy is absent from the creation mask");
    check((mask[0] & (3ull << 36)) && (mask[1] & (3ull << 20)), "dynamic code control remains advertised");

    BYTE partial[16];
    for (unsigned i = 0; i < sizeof(partial); ++i)
        partial[i] = 0x5a;
    check(GetProcessMitigationPolicy(GetCurrentProcess(), ProcessMitigationOptionsMask, partial, 9),
          "query a partial second mitigation word");
    check(partial[8] == (BYTE)mask[1] && partial[9] == 0x5a && partial[15] == 0x5a,
          "partial mitigation query writes only the requested bytes");

    DWORD enable = 1;
    SetLastError(ERROR_SUCCESS);
    check(!SetProcessMitigationPolicy(ProcessControlFlowGuardPolicy, &enable, sizeof(enable)) &&
          GetLastError() == ERROR_NOT_SUPPORTED, "enabling CFG at runtime returns ERROR_NOT_SUPPORTED");
}

static BOOL set_signature_policy(DWORD flags)
{
    return SetProcessMitigationPolicy(ProcessSignaturePolicy, &flags, sizeof(flags));
}

static void check_signature_policy_error(DWORD flags, DWORD error, const char *message)
{
    SetLastError(ERROR_SUCCESS);
    check(!set_signature_policy(flags) && GetLastError() == error, message);
}

static BOOL query_signature_policy(DWORD expected)
{
    DWORD flags = ~(DWORD)0;
    return GetProcessMitigationPolicy(GetCurrentProcess(), ProcessSignaturePolicy, &flags, sizeof(flags)) &&
           flags == expected;
}

static void signature_policy(void)
{
    check(query_signature_policy(0), "signature policy is off at startup");
    check_signature_policy_error(STORE_SIGNED_ONLY, ERROR_NOT_SUPPORTED, "StoreSignedOnly remains unsupported");
    check_signature_policy_error(MITIGATION_OPT_IN, ERROR_NOT_SUPPORTED, "MitigationOptIn remains unsupported");
    check_signature_policy_error(AUDIT_MICROSOFT_SIGNED_ONLY, ERROR_NOT_SUPPORTED,
                                 "AuditMicrosoftSignedOnly remains unsupported");
    check_signature_policy_error(AUDIT_STORE_SIGNED_ONLY, ERROR_NOT_SUPPORTED,
                                 "AuditStoreSignedOnly remains unsupported");
    check_signature_policy_error(MICROSOFT_SIGNED_ONLY | STORE_SIGNED_ONLY, ERROR_NOT_SUPPORTED,
                                 "a mixed signature request fails");
    check(query_signature_policy(0), "rejected signature modes leave the policy off");

    check(set_signature_policy(MICROSOFT_SIGNED_ONLY), "enable MicrosoftSignedOnly at runtime");
    check(query_signature_policy(MICROSOFT_SIGNED_ONLY), "query the active MicrosoftSignedOnly policy");
    check_signature_policy_error(0, ERROR_ACCESS_DENIED, "clearing MicrosoftSignedOnly is denied");
    check(query_signature_policy(MICROSOFT_SIGNED_ONLY), "MicrosoftSignedOnly remains active after the clear");
    check(set_signature_policy(MICROSOFT_SIGNED_ONLY), "repeating MicrosoftSignedOnly succeeds");
    check(query_signature_policy(MICROSOFT_SIGNED_ONLY), "repeating the policy preserves its flags");
}

static HANDLE open_image(PCWSTR path)
{
    return CreateFileW(path, GENERIC_READ | GENERIC_EXECUTE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

static NTSTATUS create_image_section(HANDLE file, HANDLE *section)
{
    return NtCreateSection(section, SECTION_MAP_READ | SECTION_MAP_EXECUTE, nullptr, nullptr,
                           PAGE_EXECUTE, SEC_IMAGE, file);
}

static BOOL image_view(HANDLE section, BOOL extended, BOOL denied)
{
    PVOID base = nullptr;
    SIZE_T size = 0;
    NTSTATUS status = extended
        ? NtMapViewOfSectionEx(section, NtCurrentProcess(), &base, nullptr, &size, 0, PAGE_EXECUTE_READ, nullptr, 0)
        : NtMapViewOfSection(section, NtCurrentProcess(), &base, 0, 0, nullptr, &size, ViewUnmap, 0, PAGE_EXECUTE_READ);
    if (!NT_SUCCESS(status))
        return denied && status == STATUS_INVALID_IMAGE_HASH && !base && !size;
    if (!base)
        return FALSE;
    BOOL unmapped = NT_SUCCESS(NtUnmapViewOfSection(NtCurrentProcess(), base));
    return !denied && size && unmapped;
}

static HANDLE unsigned_fixture(WCHAR path[MAX_PATH])
{
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!check(length >= 5 && length < MAX_PATH && !lstrcmpiW(path + length - 4, L".exe"),
               "find the test executable for the sibling DLL path"))
        return INVALID_HANDLE_VALUE;
    lstrcpyW(path + length - 4, L".dll");

    HMODULE module = LoadLibraryW(path);
    if (check(module != nullptr, "load the unsigned DLL before opt-in")) {
        DWORD (*probe)(void) = (void *)GetProcAddress(module, "QuarkSignatureFixture");
        check(probe && probe() == FIXTURE_VALUE, "call the unsigned DLL's fixture export");
        check(FreeLibrary(module) && !GetModuleHandleW(path), "unload the unsigned DLL before opt-in");
    }
    HANDLE file = open_image(path);
    check(file != INVALID_HANDLE_VALUE, "open the unsigned DLL as an image file");
    return file;
}

static DWORD WINAPI map_on_other_thread(PVOID section)
{
    return image_view(section, FALSE, TRUE) ? 0 : 1;
}

static void unsigned_image_policy(void)
{
    WCHAR path[MAX_PATH];
    HANDLE file = unsigned_fixture(path);
    HANDLE section = nullptr;
    HANDLE thread = nullptr;
    if (file != INVALID_HANDLE_VALUE) {
        NTSTATUS status = create_image_section(file, &section);
        if (check(NT_SUCCESS(status) && section, "create the unsigned SEC_IMAGE section before opt-in")) {
            check(image_view(section, FALSE, FALSE), "map the unsigned DLL before opt-in");
            check(image_view(section, TRUE, FALSE), "map the unsigned DLL with the extended API before opt-in");
            thread = CreateThread(nullptr, 0, map_on_other_thread, section, CREATE_SUSPENDED, nullptr);
            check(thread != nullptr, "create the mapping thread before opt-in");
        }
    }

    signature_policy();

    if (section) {
        check(image_view(section, FALSE, TRUE), "deny mapping the pre-existing unsigned section after opt-in");
        check(image_view(section, TRUE, TRUE), "deny extended mapping of the pre-existing unsigned section after opt-in");
    }
    if (thread) {
        if (check(ResumeThread(thread) == 1, "resume the pre-existing mapping thread after opt-in")) {
            DWORD result;
            if (!check(WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0, "wait for the other thread's mapping attempt"))
                ExitProcess(1);
            check(GetExitCodeThread(thread, &result) && result == 0,
                  "deny mapping the pre-existing unsigned section on another thread");
        }
        CloseHandle(thread);
    }
    if (file != INVALID_HANDLE_VALUE) {
        HANDLE rejected = nullptr;
        NTSTATUS status = create_image_section(file, &rejected);
        check(status == STATUS_INVALID_IMAGE_HASH && !rejected, "deny creating a new unsigned SEC_IMAGE section");
        if (rejected)
            CloseHandle(rejected);
        SetLastError(ERROR_SUCCESS);
        HMODULE module = LoadLibraryW(path);
        check(!module && GetLastError() == ERROR_INVALID_IMAGE_HASH, "deny loading the unsigned DLL after opt-in");
        if (module)
            FreeLibrary(module);
        CloseHandle(file);
    }
    if (section)
        CloseHandle(section);
}

static void rom_image_policy(void)
{
    WCHAR path[MAX_PATH];
    const WCHAR name[] = L"\\version.dll";
    BOOL wow64 = FALSE;
    if (!check(IsWow64Process(GetCurrentProcess(), &wow64), "determine the process system directory"))
        return;
    UINT length = wow64 ? GetSystemWow64DirectoryW(path, MAX_PATH) : GetSystemDirectoryW(path, MAX_PATH);
    if (!check(length && length <= MAX_PATH - ARRAYSIZE(name), "find the system version.dll path"))
        return;
    lstrcpyW(path + length, name);

    HANDLE file = open_image(path);
    if (check(file != INVALID_HANDLE_VALUE, "open the ROM system DLL after opt-in")) {
        HANDLE section = nullptr;
        NTSTATUS status = create_image_section(file, &section);
        if (check(NT_SUCCESS(status) && section, "create a ROM system DLL image section after opt-in")) {
            check(image_view(section, FALSE, FALSE), "map the ROM system DLL after opt-in");
            check(image_view(section, TRUE, FALSE), "map the ROM system DLL with the extended API after opt-in");
        }
        if (section)
            CloseHandle(section);
        CloseHandle(file);
    }
    HMODULE module = LoadLibraryW(path);
    check(module && GetProcAddress(module, "GetFileVersionInfoW"), "load the ROM system DLL after opt-in");
    if (module)
        FreeLibrary(module);
}

void mainCRTStartup(void)
{
    file_lock();
    mitigation_options();
    unsigned_image_policy();
    rom_image_policy();
    check(!failures, "QUARK STARTUP CONTRACT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}

#endif
