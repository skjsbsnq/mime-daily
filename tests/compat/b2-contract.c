/* B2 contract: legacy C: profile directory mapping, profile I/O flush, and PnP Device Parameters keys. */
#include <mime/nt.h>
#include <mime/ntapi.h>
#include <mime/win32/winbase.h>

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

static void test_profile_dirs(void)
{
    WCHAR profile[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, RTL_NUMBER_OF(profile));
    check(n > 0 && profile[0] != 0, "USERPROFILE is set");
    if (!n || !profile[0])
        return;
    static const WCHAR prefix[] = L"C:\\Users\\";
    BOOL under_c_users = n > (DWORD)(RTL_NUMBER_OF(prefix) - 1);
    for (DWORD i = 0; under_c_users && i < (DWORD)(RTL_NUMBER_OF(prefix) - 1); i++) {
        WCHAR a = profile[i], b = prefix[i];
        if (a >= L'a' && a <= L'z')
            a = (WCHAR)(a - (L'a' - L'A'));
        if (b >= L'a' && b <= L'z')
            b = (WCHAR)(b - (L'a' - L'A'));
        if (a != b)
            under_c_users = FALSE;
    }
    check(under_c_users, "USERPROFILE stays on C: drive");
    static const WCHAR *const dirs[] = {L"Desktop", L"Documents", L"Downloads", L"Music", L"Pictures", L"Videos"};
    for (unsigned i = 0; i < RTL_NUMBER_OF(dirs); i++) {
        WCHAR path[MAX_PATH];
        lstrcpynW(path, profile, RTL_NUMBER_OF(path));
        lstrcatW(path, L"\\");
        lstrcatW(path, dirs[i]);
        DWORD attrs = GetFileAttributesW(path);
        char label[64];
        lstrcpyA(label, "mapped profile directory: ");
        lstrcatA(label, i == 0 ? "Desktop" : i == 1 ? "Documents" : i == 2 ? "Downloads" : i == 3 ? "Music"
                               : i == 4 ? "Pictures" : "Videos");
        check(attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY), label);
    }
}

static void test_profile_io(void)
{
    WCHAR temp[MAX_PATH] = {}, path[MAX_PATH] = {};
    DWORD n = GetTempPathW(RTL_NUMBER_OF(temp), temp);
    check(n > 0 && n < RTL_NUMBER_OF(temp), "temp path resolves");
    if (!n || n >= RTL_NUMBER_OF(temp))
        return;
    WCHAR profile[MAX_PATH] = {};
    DWORD plen = GetEnvironmentVariableW(L"USERPROFILE", profile, RTL_NUMBER_OF(profile));
    BOOL under_profile = plen > 0 && plen < n && temp[plen] == L'\\';
    for (DWORD i = 0; under_profile && i < plen; i++) {
        WCHAR a = temp[i], b = profile[i];
        if (a >= L'a' && a <= L'z')
            a = (WCHAR)(a - (L'a' - L'A'));
        if (b >= L'a' && b <= L'z')
            b = (WCHAR)(b - (L'a' - L'A'));
        if (a != b)
            under_profile = FALSE;
    }
    check(under_profile, "temp path is inside the mapped user profile");
    if (!GetTempFileNameW(temp, L"b2f", 0, path)) {
        check(FALSE, "create temp file name");
        return;
    }
    static const char payload[] = "B2 profile path flush payload\r\n";
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 7, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
    DWORD written = 0;
    BOOL ok = file != INVALID_HANDLE_VALUE && WriteFile(file, payload, sizeof(payload) - 1, &written, nullptr) &&
              written == sizeof(payload) - 1 && FlushFileBuffers(file);
    check(ok, "write and FlushFileBuffers on profile path");
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    char got[sizeof(payload)] = {};
    file = CreateFileW(path, GENERIC_READ, 7, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD read = 0;
    ok = file != INVALID_HANDLE_VALUE && ReadFile(file, got, sizeof(payload) - 1, &read, nullptr) &&
         read == sizeof(payload) - 1 && !memcmp(got, payload, sizeof(payload) - 1);
    check(ok, "reopen profile path and verify flushed data");
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    check(DeleteFileW(path), "remove profile temp file");
}

static void test_pnp_device_parameters(void)
{
    HKEY pci = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum\\PCI", 0, KEY_READ, &pci) !=
        ERROR_SUCCESS) {
        check(FALSE, "open Enum\\PCI");
        return;
    }
    unsigned instances = 0, params = 0;
    WCHAR hardware[160];
    for (DWORD i = 0;; i++) {
        DWORD hchars = RTL_NUMBER_OF(hardware);
        if (RegEnumKeyExW(pci, i, hardware, &hchars, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
            break;
        HKEY vendor = nullptr;
        if (RegOpenKeyExW(pci, hardware, 0, KEY_READ, &vendor) != ERROR_SUCCESS)
            continue;
        WCHAR instance[160];
        for (DWORD j = 0;; j++) {
            DWORD ichars = RTL_NUMBER_OF(instance);
            if (RegEnumKeyExW(vendor, j, instance, &ichars, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
                break;
            instances++;
            WCHAR sub[200];
            lstrcpynW(sub, instance, RTL_NUMBER_OF(sub));
            lstrcatW(sub, L"\\Device Parameters");
            HKEY key = nullptr;
            if (RegOpenKeyExW(vendor, sub, 0, KEY_READ, &key) == ERROR_SUCCESS) {
                params++;
                RegCloseKey(key);
            }
        }
        RegCloseKey(vendor);
    }
    RegCloseKey(pci);
    check(instances > 0, "Enum\\PCI has scanned devices");
    check(params > 0 && params <= instances, "PCI devices have Device Parameters keys");
}

void mainCRTStartup(void)
{
    test_profile_dirs();
    test_profile_io();
    test_pnp_device_parameters();
    check(failures == 0, "REGRESSION PASS b2-contract");
    ExitProcess(failures ? 1 : 0);
}
