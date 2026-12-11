#include "batch28-check.h"
#include <mime/ntapi.h>

NTSYSCALLAPI NTSTATUS NTAPI NtAdjustPrivilegesToken(HANDLE, BOOLEAN, PVOID, ULONG, PVOID, PULONG);
NTSYSCALLAPI NTSTATUS NTAPI NtDuplicateToken(HANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, BOOLEAN, ULONG, PHANDLE);

static void test_debugger_state(void)
{
    UCHAR flags[] = {0xcc, 0xcc, 0xcc, 0xcc};
    ULONG size = 0;
    EXPECT(NtQuerySystemInformation(SystemKernelDebuggerInformationEx, flags, 2, &size), STATUS_INFO_LENGTH_MISMATCH);
    REQUIRE(size == 3 && flags[0] == 0xcc && flags[1] == 0xcc);
    EXPECT(NtQuerySystemInformation(SystemKernelDebuggerInformationEx, flags, sizeof(flags), &size), STATUS_SUCCESS);
    REQUIRE(size == 3 && flags[0] == FALSE && flags[1] == FALSE && flags[2] == FALSE && flags[3] == 0xcc);
    EXPECT(NtQuerySystemInformation(SystemKernelDebuggerInformation, flags, sizeof(flags), &size), STATUS_SUCCESS);
    REQUIRE(size == 2 && flags[0] == FALSE && flags[1] == TRUE);
}

static void test_diagnostic_requests(void)
{
    /* Use an impersonation token so the calls exercise the effective caller's privileges. */
    enum { TokenDuplicate = 2, TokenImpersonate = 4, TokenQuery = 8, TokenAdjustPrivileges = 0x20 };
    HANDLE primary, effective;
    EXPECT(NtOpenProcessToken(NtCurrentProcess(), TokenDuplicate, &primary), STATUS_SUCCESS);
    struct { ULONG Length, ImpersonationLevel; UCHAR ContextTrackingMode, EffectiveOnly; } qos = {12, 2, 0, 0};
    OBJECT_ATTRIBUTES attributes = {sizeof(attributes), nullptr, nullptr, 0, nullptr, &qos};
    EXPECT(NtDuplicateToken(primary, TokenImpersonate | TokenQuery | TokenAdjustPrivileges, &attributes, FALSE, 2,
                            &effective), STATUS_SUCCESS);
    EXPECT(NtClose(primary), STATUS_SUCCESS);
    EXPECT(NtAdjustPrivilegesToken(effective, TRUE, nullptr, 0, nullptr, nullptr), STATUS_SUCCESS);
    EXPECT(NtSetInformationThread(NtCurrentThread(), ThreadImpersonationToken, &effective, sizeof(effective)),
           STATUS_SUCCESS);

    ULONG copy = 0x11223344, size = 0xaabbccdd;
    EXPECT(NtSystemDebugControl(0, nullptr, 0, &copy, sizeof(copy), &size), STATUS_DEBUGGER_INACTIVE);
    EXPECT(NtSystemDebugControl(0x1d, nullptr, 0, &copy, sizeof(copy), &size), STATUS_ACCESS_DENIED);
    EXPECT(NtSystemDebugControl(0x25, nullptr, 0, &copy, sizeof(copy), &size), STATUS_ACCESS_DENIED);
    EXPECT(NtSetSystemInformation(SystemProcessorMicrocodeUpdateInformation, &copy, sizeof(copy)),
           STATUS_PRIVILEGE_NOT_HELD);

    struct { ULONG Count; LUID Luid; ULONG Attributes; } privilege = {1, {20, 0}, 2};
    EXPECT(NtAdjustPrivilegesToken(effective, FALSE, &privilege, 0, nullptr, nullptr), STATUS_SUCCESS);
    EXPECT(NtSystemDebugControl(0x1d, nullptr, 0, &copy, sizeof(copy), &size), STATUS_DEBUGGER_INACTIVE);
    EXPECT(NtSystemDebugControl(0x25, nullptr, 0, &copy, sizeof(copy), &size), STATUS_DEVICE_NOT_READY);
    privilege.Luid.LowPart = 10;
    EXPECT(NtAdjustPrivilegesToken(effective, FALSE, &privilege, 0, nullptr, nullptr), STATUS_SUCCESS);
    EXPECT(NtSetSystemInformation(SystemProcessorMicrocodeUpdateInformation, &copy, sizeof(copy)),
           STATUS_NOT_SUPPORTED);
    REQUIRE(copy == 0x11223344 && size == 0xaabbccdd);

    HANDLE revert = nullptr;
    EXPECT(NtSetInformationThread(NtCurrentThread(), ThreadImpersonationToken, &revert, sizeof(revert)),
           STATUS_SUCCESS);
    EXPECT(NtClose(effective), STATUS_SUCCESS);
}

static void test_display(void)
{
    ULONG graphics[8] = {0x11223344}, size = 0xaabbccdd;
    EXPECT(NtQuerySystemInformation(SystemBootGraphicsInformation, graphics, sizeof(graphics), &size),
           STATUS_NOT_SUPPORTED);
    REQUIRE(graphics[0] == 0x11223344 && size == 0xaabbccdd);

    WCHAR line[] = L"Batch 26C terminal output\r\n";
    UNICODE_STRING text = {sizeof(line) - sizeof(WCHAR), sizeof(line), line};
    EXPECT(NtDisplayString(nullptr), STATUS_SUCCESS);
    EXPECT(NtDisplayString(&text), STATUS_SUCCESS);
    text.Length = 1;
    EXPECT(NtDisplayString(&text), STATUS_OBJECT_NAME_INVALID);
    text.Length = sizeof(WCHAR);
    text.Buffer = (PWSTR)(ULONG_PTR)1;
    EXPECT(NtDisplayString(&text), STATUS_ACCESS_VIOLATION);
}

void mainCRTStartup(void)
{
    test_debugger_state();
    test_diagnostic_requests();
    test_display();
    message("REGRESSION PASS batch26c-companions\r\n");
    ExitProcess(0);
}
