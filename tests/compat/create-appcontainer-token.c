#include <mime/ntrtlsec.h>
#include <mime/win32/winbase.h>

DECLSPEC_IMPORT BOOL WINAPI OpenProcessToken(HANDLE, DWORD, PHANDLE);
DECLSPEC_IMPORT BOOL WINAPI CreateRestrictedToken(HANDLE, DWORD, DWORD, PSID_AND_ATTRIBUTES, DWORD, PVOID,
                                                  DWORD, PSID_AND_ATTRIBUTES, PHANDLE);
DECLSPEC_IMPORT BOOL WINAPI GetTokenInformation(HANDLE, DWORD, PVOID, DWORD, DWORD *);
DECLSPEC_IMPORT BOOL WINAPI ConvertStringSidToSidW(PCWSTR, PSID *);
DECLSPEC_IMPORT BOOL WINAPI EqualSid(PSID, PSID);
DECLSPEC_IMPORT BOOL WINAPI CreateProcessAsUserW(HANDLE, LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES,
                                                 BOOL, DWORD, LPVOID, LPCWSTR, LPSTARTUPINFOW, LPPROCESS_INFORMATION);
DECLSPEC_IMPORT BOOL WINAPI DuplicateTokenEx(HANDLE, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, PHANDLE);
DECLSPEC_IMPORT BOOL WINAPI SetThreadToken(PHANDLE, HANDLE);

#define TOKEN_DUPLICATE 0x0002
#define TOKEN_QUERY 0x0008
#define TOKEN_IMPERSONATE 0x0004
#define DISABLE_MAX_PRIVILEGE 0x0001
#define SE_GROUP_ENABLED 0x0004
#define CREATE_SUSPENDED 0x00000004
enum { TokenIsAppContainer = 29, TokenCapabilities, TokenAppContainerSid };
enum { TokenImpersonation = 2 };

typedef struct {
    PSID AppContainerSid;
    PSID_AND_ATTRIBUTES Capabilities;
    DWORD CapabilityCount, Reserved;
} SECURITY_CAPABILITIES;

static BOOL (WINAPI *create_token)(HANDLE, SECURITY_CAPABILITIES *, PHANDLE);
static unsigned failures;

static BOOL has_child_argument(void)
{
    PCWSTR command = GetCommandLineW();
    for (SIZE_T i = 0; command && command[i]; i++) {
        static const WCHAR child[] = L"--child";
        SIZE_T j = 0;
        while (child[j] && command[i + j] == child[j])
            j++;
        if (!child[j])
            return TRUE;
    }
    return FALSE;
}

static BOOL check(BOOL ok, const char *name)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, name, lstrlenA(name), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
    return ok;
}

static void print_error(const char *name, DWORD error)
{
    static const char digits[] = "0123456789ABCDEF";
    char text[64];
    SIZE_T length = 0;
    DWORD written;
    while (name[length])
        length++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), name, length, &written, nullptr);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), " (error=0x", 10, &written, nullptr);
    for (int shift = 28, i = 0; shift >= 0; shift -= 4, i++)
        text[i] = digits[(error >> shift) & 0xF];
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, 8, &written, nullptr);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), ")\r\n", 3, &written, nullptr);
}

static void check_token(HANDLE source, SECURITY_CAPABILITIES *caps, const char *name)
{
    HANDLE token = nullptr;
    if (!check(create_token(source, caps, &token) && token, name))
        return;

    DWORD flag = 0, size;
    struct {
        PSID Sid;
        BYTE data[SECURITY_MAX_SID_SIZE];
    } package;
    struct {
        DWORD GroupCount;
        SID_AND_ATTRIBUTES Groups[1];
        BYTE data[SECURITY_MAX_SID_SIZE];
    } groups;
    check(GetTokenInformation(token, TokenIsAppContainer, &flag, sizeof(flag), &size) && flag == 1,
          "TokenIsAppContainer");
    check(GetTokenInformation(token, TokenAppContainerSid, &package, sizeof(package), &size) &&
          package.Sid && EqualSid(package.Sid, caps->AppContainerSid), "TokenAppContainerSid");
    check(GetTokenInformation(token, TokenCapabilities, &groups, sizeof(groups), &size) &&
          groups.GroupCount == caps->CapabilityCount &&
          (!groups.GroupCount || (groups.Groups[0].Sid && EqualSid(groups.Groups[0].Sid, caps->Capabilities[0].Sid) &&
                                  (groups.Groups[0].Attributes & SE_GROUP_ENABLED))), "TokenCapabilities");
    check(CloseHandle(token), "close AppContainer token");
}

static void check_failure(HANDLE source, SECURITY_CAPABILITIES *caps, DWORD error, const char *name)
{
    HANDLE out = INVALID_HANDLE_VALUE;
    SetLastError(0);
    BOOL ok = create_token(source, caps, &out);
    check(!ok && GetLastError() == error && out == INVALID_HANDLE_VALUE, name);
    if (ok && out && out != INVALID_HANDLE_VALUE)
        CloseHandle(out);
}

static void check_lowbox_process(HANDLE lowbox)
{
    WCHAR image[1024], command[1100];
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION process = {};
    BOOL path = GetModuleFileNameW(nullptr, image, RTL_NUMBER_OF(image)) != 0;
    if (path) {
        lstrcpyW(command, L"\"");
        lstrcatW(command, image);
        lstrcatW(command, L"\" --child");
    }
    BOOL made = path && CreateProcessAsUserW(lowbox, image, command, nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                                             nullptr, &startup, &process);
    check(made, "CreateProcessAsUserW accepts restricted LowBox token without privilege");
    if (!made) {
        print_error("CreateProcessAsUserW", GetLastError());
        return;
    }

    HANDLE impersonation = nullptr;
    BOOL duplicated = DuplicateTokenEx(lowbox, TOKEN_IMPERSONATE | TOKEN_QUERY, nullptr, 2, TokenImpersonation,
                                       &impersonation);
    check(duplicated && impersonation, "duplicate LowBox token for impersonation");
    if (duplicated) {
        check(SetThreadToken(nullptr, impersonation), "SetThreadToken accepts same-package LowBox token");
        SetThreadToken(nullptr, nullptr);
    }
    if (impersonation)
        CloseHandle(impersonation);
    BOOL resumed = ResumeThread(process.hThread) != (DWORD)-1;
    DWORD code = 0;
    DWORD wait = resumed ? WaitForSingleObject(process.hProcess, 10000) : WAIT_FAILED;
    if (wait != WAIT_OBJECT_0)
        TerminateProcess(process.hProcess, 88);
    BOOL exited = resumed && wait == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess, &code) && code == 0;
    check(exited, "LowBox child exits successfully");
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}

static void run(void)
{
    HMODULE module = GetModuleHandleW(L"kernelbase.dll");
    if (!check(module != nullptr, "get kernelbase.dll"))
        return;
    create_token = (BOOL (WINAPI *)(HANDLE, SECURITY_CAPABILITIES *, PHANDLE))
        GetProcAddress(module, "CreateAppContainerToken");
    if (!check(create_token != nullptr, "resolve CreateAppContainerToken"))
        return;

    PSID package = nullptr, capability = nullptr, users = nullptr;
    HANDLE process = nullptr, restricted = nullptr;
    SID_AND_ATTRIBUTES restricted_sid = {};
    /* BUILTIN\Users has read/execute access to system images in the test VM. */
    if (!check(ConvertStringSidToSidW(L"S-1-15-2-1-2-3-4-5-6-7", &package) &&
               ConvertStringSidToSidW(L"S-1-15-3-1", &capability) &&
               ConvertStringSidToSidW(L"S-1-5-32-545", &users), "create package, capability, and restriction SIDs"))
        goto done;
    restricted_sid.Sid = users;
    if (!check(OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &process) &&
               CreateRestrictedToken(process, DISABLE_MAX_PRIVILEGE, 0, nullptr, 0, nullptr, 1, &restricted_sid,
                                     &restricted), "create restricted primary token"))
        goto done;

    SID_AND_ATTRIBUTES enabled = {capability, SE_GROUP_ENABLED};
    SECURITY_CAPABILITIES caps = {package, nullptr, 0, 0};
    check_token(restricted, &caps, "restricted token without capabilities");
    caps.Capabilities = &enabled;
    caps.CapabilityCount = 1;
    check_token(restricted, &caps, "restricted token with one enabled capability");
    caps.CapabilityCount = 0;
    check_token(restricted, &caps, "ignore unused capability array");
    caps.Capabilities = nullptr;
    check_token(nullptr, &caps, "current process token");

    /* A supplied handle must be used even when it lacks TOKEN_DUPLICATE. */
    HANDLE query;
    if (check(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &query), "open query-only source")) {
        check_failure(query, &caps, ERROR_ACCESS_DENIED, "respect source token access rights");
        CloseHandle(query);
    }

    HANDLE lowbox = nullptr;
    caps.Capabilities = &enabled;
    caps.CapabilityCount = 1;
    if (check(create_token(restricted, &caps, &lowbox) && lowbox, "create LowBox token for process launch"))
        check_lowbox_process(lowbox);
    if (lowbox)
        check(CloseHandle(lowbox), "close LowBox process token");
    caps.Capabilities = nullptr;
    caps.CapabilityCount = 0;

    SetLastError(0);
    check(!create_token(restricted, &caps, nullptr) && GetLastError() == ERROR_INVALID_PARAMETER, "null output");
    check_failure(restricted, nullptr, ERROR_INVALID_PARAMETER, "null security capabilities");
    caps.Reserved = 1;
    check_failure(restricted, &caps, ERROR_INVALID_PARAMETER, "nonzero Reserved");
    caps.Reserved = 0;
    caps.AppContainerSid = nullptr;
    check_failure(restricted, &caps, ERROR_INVALID_PARAMETER, "null package SID");
    caps.AppContainerSid = package;
    caps.CapabilityCount = 1;
    check_failure(restricted, &caps, ERROR_INVALID_PARAMETER, "missing capability array");
    caps.CapabilityCount = 0;
    caps.AppContainerSid = capability;
    check_failure(nullptr, &caps, ERROR_INVALID_PARAMETER, "reject a capability SID as a package SID");
done:
    if (restricted)
        check(CloseHandle(restricted), "caller retains restricted token");
    if (process)
        CloseHandle(process);
    if (capability)
        LocalFree(capability);
    if (users)
        LocalFree(users);
    if (package)
        LocalFree(package);
}

void mainCRTStartup(void)
{
    if (has_child_argument())
        ExitProcess(0);
    run();
    if (!failures)
        check(TRUE, "REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
