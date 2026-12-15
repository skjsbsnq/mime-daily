#include <mime/ntapi.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static BOOL contains(const WCHAR *line, const WCHAR *needle)
{
    for (; *line; line++) {
        const WCHAR *a = line, *b = needle;
        while (*a && *b && *a == *b) {
            a++;
            b++;
        }
        if (!*b)
            return TRUE;
    }
    return FALSE;
}

static void init_unicode(UNICODE_STRING *text, const WCHAR *string, SIZE_T chars)
{
    text->Length = (USHORT)(chars * sizeof(WCHAR));
    text->MaximumLength = (USHORT)((chars + 1) * sizeof(WCHAR));
    text->Buffer = (PWSTR)string;
}

void mainCRTStartup(void)
{
    if (contains(GetCommandLineW(), L"--u1-child"))
        ExitProcess(0);

    WCHAR image_path[MAX_PATH] = {};
    WCHAR cwd[MAX_PATH] = {};
    WCHAR command[MAX_PATH + 64] = {};
    DWORD image_len = GetModuleFileNameW(nullptr, image_path, ARRAYSIZE(image_path));
    DWORD cwd_len = GetCurrentDirectoryW(ARRAYSIZE(cwd), cwd);
    check(image_len > 0 && image_len < ARRAYSIZE(image_path) && cwd_len > 0 && cwd_len < ARRAYSIZE(cwd),
          "resolve self path and directory");
    if (!image_len || !cwd_len)
        ExitProcess(1);

    lstrcpyW(command, L"\"");
    lstrcatW(command, image_path);
    lstrcatW(command, L"\" --u1-child");
    LPWCH environment = GetEnvironmentStringsW();
    SIZE_T environment_bytes = 0;
    if (environment) {
        const WCHAR *p = environment;
        while (*p) {
            SIZE_T length = lstrlenW(p);
            environment_bytes += (length + 1) * sizeof(WCHAR);
            p += length + 1;
        }
        environment_bytes += sizeof(WCHAR);
    }
    check(environment != nullptr, "capture environment");

    RTL_USER_PROCESS_PARAMETERS pp = {};
    pp.MaximumLength = pp.Length = sizeof(pp);
    pp.Flags = RTL_USER_PROC_PARAMS_NORMALIZED;
    init_unicode(&pp.ImagePathName, image_path, image_len);
    init_unicode(&pp.CommandLine, command, lstrlenW(command));
    init_unicode(&pp.CurrentDirectory.DosPath, cwd, cwd_len);
    pp.Environment = environment;
    pp.EnvironmentSize = environment_bytes;

    PS_CREATE_INFO ci = {};
    ci.Size = sizeof(ci);
    ci.State = PsCreateInitialState;
    ci.InitState.InitFlags = 1;
    HANDLE process = nullptr, thread = nullptr;
    NTSTATUS status = NtCreateUserProcess(&process, &thread, PROCESS_ALL_ACCESS, THREAD_ALL_ACCESS, nullptr, nullptr,
                                          0, 1, &pp, &ci, nullptr);
    check(NT_SUCCESS(status) && process && thread, "NtCreateUserProcess creates suspended child");
    if (NT_SUCCESS(status)) {
        check(ci.State == PsCreateSuccess, "PS_CREATE_INFO reports success state");
        check(ci.SuccessState.FileHandle != nullptr && ci.SuccessState.SectionHandle != nullptr,
              "InitFlags requests image file and section handles");
        check(ci.SuccessState.UserProcessParametersNative != 0 && ci.SuccessState.PebAddressNative != 0,
              "success state reports process parameters and native PEB");
        check(ci.SuccessState.CurrentParameterFlags == pp.Flags, "success state reports parameter flags");
        if (ci.SuccessState.FileHandle)
            CloseHandle(ci.SuccessState.FileHandle);
        if (ci.SuccessState.SectionHandle)
            CloseHandle(ci.SuccessState.SectionHandle);
        TerminateProcess(process, 0);
        CloseHandle(thread);
        CloseHandle(process);
    }

    PS_CREATE_INFO no_output = {};
    no_output.Size = sizeof(no_output);
    no_output.State = PsCreateInitialState;
    process = nullptr;
    thread = nullptr;
    status = NtCreateUserProcess(&process, &thread, PROCESS_ALL_ACCESS, THREAD_ALL_ACCESS, nullptr, nullptr, 0, 1,
                                 &pp, &no_output, nullptr);
    check(NT_SUCCESS(status) && no_output.State == PsCreateSuccess && no_output.SuccessState.FileHandle == nullptr &&
              no_output.SuccessState.SectionHandle == nullptr,
          "InitFlags without output handles returns success without extra handles");
    if (NT_SUCCESS(status)) {
        TerminateProcess(process, 0);
        CloseHandle(thread);
        CloseHandle(process);
    }

    PS_CREATE_INFO bad = {};
    bad.Size = sizeof(bad);
    bad.State = PsCreateMaximumStates;
    process = nullptr;
    thread = nullptr;
    status = NtCreateUserProcess(&process, &thread, PROCESS_ALL_ACCESS, THREAD_ALL_ACCESS, nullptr, nullptr, 0, 1,
                                 &pp, &bad, nullptr);
    check(status == STATUS_INVALID_PARAMETER && !process && !thread, "invalid PS_CREATE_STATE is rejected");

    if (environment)
        FreeEnvironmentStringsW(environment);
    check(!failures, "U1 PROCESS CREATE REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
