#include "../../batch28-check.h"
#include <mime/win32/winsvc.h>

void mainCRTStartup(void)
{
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
    REQUIRE(manager);
    SC_HANDLE service = CreateServiceW(manager, L"MimeWinAccelContract", nullptr, SERVICE_ALL_ACCESS,
        SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
        L"\\SystemRoot\\System32\\drivers\\MimeWinAccelContract.sys", nullptr, nullptr, nullptr, nullptr, nullptr);
    REQUIRE(service);
    BOOL loaded = StartServiceW(service, 0, nullptr);
    SERVICE_STATUS status;
    BOOL unloaded = loaded && ControlService(service, SERVICE_CONTROL_STOP, &status);
    BOOL deleted = DeleteService(service);
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    REQUIRE(loaded && unloaded && deleted);
    message("REGRESSION PASS native winaccel import and load\r\n");
    ExitProcess(0);
}
