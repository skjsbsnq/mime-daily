#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>

static void line(const char *message)
{
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), message, lstrlenA(message), &written, nullptr);
}

static void error(const char *message, DWORD code)
{
    char digits[] = "0x00000000\r\n";
    for (unsigned i = 0; i < 8; ++i)
        digits[2 + i] = "0123456789abcdef"[(code >> (28 - i * 4)) & 15];
    line(message);
    line(digits);
}

static void run(BOOL deny_unsigned)
{
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
    if (!manager) {
        error("FAIL open service manager: ", GetLastError());
        ExitProcess(1);
    }
    SC_HANDLE service = CreateServiceW(manager, L"MimeKernelContractTest", nullptr, SERVICE_ALL_ACCESS,
                                      SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                      L"\\SystemRoot\\System32\\drivers\\MimeKernelContractTest.sys",
                                      nullptr, nullptr, nullptr, nullptr, nullptr);
    if (!service) {
        error("FAIL create temporary driver service: ", GetLastError());
        CloseServiceHandle(manager);
        ExitProcess(1);
    }
    BOOL pass = TRUE;
    for (unsigned i = 0; i < 2; ++i) {
        SERVICE_STATUS status = {};
        BOOL started = StartServiceW(service, 0, nullptr);
        DWORD start_error = started ? ERROR_SUCCESS : GetLastError();
        if (deny_unsigned && !started && start_error == ERROR_INVALID_IMAGE_HASH)
            continue;
        if (!started || deny_unsigned) {
            error(deny_unsigned ? "FAIL expected unsigned driver denial: " : "FAIL load kernel contract driver: ",
                  start_error);
            pass = FALSE;
            if (!started)
                break;
        }
        if (!ControlService(service, SERVICE_CONTROL_STOP, &status)) {
            error("FAIL unload kernel contract driver: ", GetLastError());
            pass = FALSE;
            break;
        }
        if (!pass)
            break;
    }
    if (!DeleteService(service)) {
        error("FAIL remove temporary driver service: ", GetLastError());
        pass = FALSE;
    }
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    if (pass)
        line(deny_unsigned ? "REGRESSION PASS kernel contract unsigned disk driver denied twice\r\n"
                          : "REGRESSION PASS kernel contract driver load and reload\r\n");
    ExitProcess(!pass);
}

void mainCRTStartup(void)
{
    const WCHAR *command = GetCommandLineW();
    // The worker appends one unquoted mode argument to the executable path.
    const WCHAR *end = command + lstrlenW(command);
    const WCHAR mode[] = L" deny-unsigned";
    run(end - command >= ARRAYSIZE(mode) - 1 && !lstrcmpW(end - (ARRAYSIZE(mode) - 1), mode));
}
