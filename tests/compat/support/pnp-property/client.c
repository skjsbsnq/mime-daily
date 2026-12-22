/* User-side client for the kernel IoGetDeviceProperty regression in driver.c.
 * The kernel image policy admits the fixture only when it is part of the guest image set, as in the private
 * acceptance kernel; a production Mime refuses every driver that is not in its ROM list. */
#include <mime/nt.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>

#define TEST_INSTANCE_KEY L"SYSTEM\\CurrentControlSet\\Enum\\PCI\\VEN_FFFF&DEV_FFF0&SUBSYS_00000000&REV_00"
#define TEST_SERVICE_NAME L"MimePnpPropertyTest"
#define TEST_DRIVER_PATH L"\\SystemRoot\\System32\\drivers\\MimePnpPropertyTest.sys"

static unsigned failures;

static void check(BOOL ok, const char *label)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, label, (DWORD)lstrlenA(label), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static void cleanup_registry(void)
{
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, TEST_INSTANCE_KEY);
}

static void test_device_properties(void)
{
    cleanup_registry();
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
    if (!manager) {
        check(FALSE, "open service manager");
        cleanup_registry();
        return;
    }
    SC_HANDLE stale = OpenServiceW(manager, TEST_SERVICE_NAME, SERVICE_ALL_ACCESS);
    if (stale) {
        SERVICE_STATUS status = {};
        ControlService(stale, SERVICE_CONTROL_STOP, &status);
        DeleteService(stale);
        CloseServiceHandle(stale);
    }
    SC_HANDLE service = CreateServiceW(manager, TEST_SERVICE_NAME, nullptr, SERVICE_ALL_ACCESS,
                                       SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                       TEST_DRIVER_PATH, nullptr, nullptr, nullptr, nullptr, nullptr);
    check(service != nullptr, "create kernel property test service");
    if (service) {
        BOOL started = StartServiceW(service, 0, nullptr);
        check(started, "kernel driver passed the IoGetDeviceProperty contract");
        if (started) {
            SERVICE_STATUS status = {};
            BOOL stopped = ControlService(service, SERVICE_CONTROL_STOP, &status);
            check(stopped, "unload kernel property test driver");
        }
        check(DeleteService(service), "remove kernel property test service");
        CloseServiceHandle(service);
    }
    CloseServiceHandle(manager);
    cleanup_registry();
    HKEY leftover = nullptr;
    BOOL gone = RegOpenKeyExW(HKEY_LOCAL_MACHINE, TEST_INSTANCE_KEY, 0, KEY_READ, &leftover) != ERROR_SUCCESS;
    if (leftover)
        RegCloseKey(leftover);
    check(gone, "remove temporary Enum test key");
}

void mainCRTStartup(void)
{
    test_device_properties();
    check(failures == 0, "REGRESSION PASS pnp-property");
    ExitProcess(failures != 0);
}
