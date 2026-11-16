#include <mime/win32/setupapi.h>

typedef BOOL (WINAPI *ENUM_DRIVER)(HDEVINFO, PSP_DEVINFO_DATA, DWORD, DWORD, PVOID);
typedef BOOL (WINAPI *DRIVER_PARAMS)(HDEVINFO, PSP_DEVINFO_DATA, PVOID, PVOID);
static unsigned failures;
static void report(BOOL ok, const char *text)
{
    DWORD n = 0, written;
    while (text[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), text, n, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &written, 0);
    failures += !ok;
}
void mainCRTStartup(void)
{
    HMODULE module = LoadLibraryW(L"setupapi.dll");
    ENUM_DRIVER enum_a = (ENUM_DRIVER)GetProcAddress(module, "SetupDiEnumDriverInfoA");
    ENUM_DRIVER enum_w = (ENUM_DRIVER)GetProcAddress(module, "SetupDiEnumDriverInfoW");
    DRIVER_PARAMS params_a = (DRIVER_PARAMS)GetProcAddress(module, "SetupDiGetDriverInstallParamsA");
    DRIVER_PARAMS params_w = (DRIVER_PARAMS)GetProcAddress(module, "SetupDiGetDriverInstallParamsW");
    report(enum_a && enum_w && params_a && params_w, "ANSI and Unicode driver-list entry points resolve");
    if (!enum_a || !enum_w || !params_a || !params_w) ExitProcess(1);
    HDEVINFO set = SetupDiCreateDeviceInfoList(0, 0);
    if (set == INVALID_HANDLE_VALUE) ExitProcess(2);
    DWORD buffer[512];
    for (unsigned i = 0; i < 512; i++) buffer[i] = 0xa5a5a5a5;
    /* SP_DRVINFO_DATA_V2 is packed to one byte on x86 and eight on x64. */
    buffer[0] = sizeof(void *) == 8 ? 800 : 796;
    report(!enum_a(INVALID_HANDLE_VALUE, 0, 1, 0, buffer) && GetLastError() == ERROR_INVALID_HANDLE,
           "ANSI enumeration rejects invalid set handles");
    report(!params_a(INVALID_HANDLE_VALUE, 0, buffer, buffer + 256) && GetLastError() == ERROR_INVALID_HANDLE,
           "ANSI parameter query rejects invalid set handles");
    report(!enum_a(set, 0, 0, 0, buffer) && GetLastError() == ERROR_INVALID_PARAMETER,
           "invalid driver-list type is rejected");
    report(!enum_a(set, 0, 2, 0, buffer) && GetLastError() == ERROR_INVALID_PARAMETER,
           "compatible-driver list requires a device");
    report(!enum_a(set, 0, 1, 0, buffer) && GetLastError() == ERROR_NO_MORE_ITEMS,
           "ANSI empty global list reports no driver records");
    buffer[0] = sizeof(void *) == 8 ? 1568 : 1564;
    report(!enum_w(set, 0, 1, 0, buffer) && GetLastError() == ERROR_NO_MORE_ITEMS,
           "Unicode empty global list has the same result");
    report(!params_a(set, 0, buffer, buffer + 256) && GetLastError() == ERROR_INVALID_PARAMETER,
           "ANSI query does not invent driver installation parameters");
    report(!params_w(set, 0, buffer, buffer + 256) && GetLastError() == ERROR_INVALID_PARAMETER,
           "Unicode query has the same empty-list result");
    BOOL intact = TRUE;
    for (unsigned i = 1; i < 512; i++) if (buffer[i] != 0xa5a5a5a5) intact = FALSE;
    report(intact, "failed enumeration and queries leave output storage untouched");
    SP_DEVINFO_DATA invalid_device = {.cbSize = sizeof(invalid_device)};
    report(!enum_a(set, &invalid_device, 2, 0, buffer), "foreign device element is rejected");
    SetupDiDestroyDeviceInfoList(set);
    FreeLibrary(module);
    report(!failures, "SETUPAPI DRIVER ANSI REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
