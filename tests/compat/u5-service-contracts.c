/* U5 service contracts: BthServ/BthGatt RPC procedures, service MUI query and catalog hashing. */
#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>
#include <mime/win32/rpc.h>
#include <mime/win32/wintrust.h>
#include <mime/win32/bcrypt.h>
#include "../../guest/lib/localrpc/client.h"
#define BTHSERV_CLIENT_ONLY
#define BTHGATT_CLIENT_ONLY
#include "../../gen/bthserv/bthserv.h"

WINTRUSTAPI BOOL WINAPI CryptCATAdminAcquireContext2(HCATADMIN *, const GUID *, PCWSTR, const void *, DWORD);
WINTRUSTAPI BOOL WINAPI CryptCATAdminReleaseContext(HCATADMIN, DWORD);
WINTRUSTAPI BOOL WINAPI CryptCATAdminCalcHashFromFileHandle(HANDLE, DWORD *, BYTE *, DWORD);
WINTRUSTAPI BOOL WINAPI CryptCATAdminCalcHashFromFileHandle2(HCATADMIN, HANDLE, DWORD *, BYTE *, DWORD);

void *WINAPI MIDL_user_allocate(size_t size) { return LocalAlloc(LMEM_FIXED, size); }
void WINAPI MIDL_user_free(void *p) { LocalFree(p); }

static unsigned failures;

static void message(const char *text)
{
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, lstrlenA(text), &written, nullptr);
}

static BOOL check(BOOL ok, const char *name)
{
    message(ok ? "PASS " : "FAIL ");
    message(name);
    message("\r\n");
    if (!ok)
        failures++;
    return ok;
}

static BOOL check_value(const char *name, LONG actual, LONG expected)
{
    if (actual == expected)
        return check(TRUE, name);
    char line[192];
    _snprintf(line, sizeof(line), "FAIL %s returned 0x%08lx, expected 0x%08lx\r\n", name, (ULONG)actual,
              (ULONG)expected);
    message(line);
    failures++;
    return FALSE;
}

static BOOL catalog_hash(void)
{
    WCHAR path[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, path);
    if (!n || n + 32 >= MAX_PATH)
        return check(FALSE, "catalog temp path");
    wcscat(path, L"mime-u5-catalog-hash.bin");
    DeleteFileW(path);
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
    if (!check(file != INVALID_HANDLE_VALUE, "catalog fixture create"))
        return FALSE;
    DWORD written = 0;
    BOOL ok = check(WriteFile(file, "abc", 3, &written, nullptr) && written == 3, "catalog fixture write");
    static const BYTE sha1[20] = {0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e,
                                  0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d};
    static const BYTE sha256[32] = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40,
                                    0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17,
                                    0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    BYTE hash[32];
    DWORD size = sizeof(hash);
    ok &= check(CryptCATAdminAcquireContext2(nullptr, nullptr, L"SHA256", nullptr, 0) == FALSE &&
                    GetLastError() == ERROR_INVALID_PARAMETER,
                "catalog rejects missing admin");
    HCATADMIN admin = nullptr;
    ok &= check(CryptCATAdminAcquireContext2(&admin, nullptr, L"SHA256", nullptr, 0), "catalog acquire sha256");
    if (admin) {
        memset(hash, 0, sizeof(hash));
        ok &= check(CryptCATAdminCalcHashFromFileHandle2(admin, file, &size, hash, 0), "catalog sha256 hash");
        ok &= check_value("catalog sha256 size", size, sizeof(sha256));
        ok &= check(memcmp(hash, sha256, sizeof(sha256)) == 0, "catalog sha256 bytes");
        ok &= check(CryptCATAdminReleaseContext(admin, 0), "catalog release");
    }
    size = sizeof(hash);
    memset(hash, 0, sizeof(hash));
    ok &= check(CryptCATAdminCalcHashFromFileHandle(file, &size, hash, 0), "catalog sha1 hash");
    ok &= check_value("catalog sha1 size", size, sizeof(sha1));
    ok &= check(memcmp(hash, sha1, sizeof(sha1)) == 0, "catalog sha1 bytes");
    CloseHandle(file);
    DeleteFileW(path);
    return ok;
}

static BOOL service_query(void)
{
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!check(manager != nullptr, "service open manager"))
        return FALSE;
    BOOL ok = TRUE;
    SC_HANDLE service = OpenServiceW(manager, L"bthserv", SERVICE_QUERY_CONFIG);
    ok &= check(service != nullptr, "service open bthserv query config");
    if (service) {
        BYTE buffer[4096];
        DWORD needed = 0;
        memset(buffer, 0, sizeof(buffer));
        ok &= check(QueryServiceConfigW(service, (LPQUERY_SERVICE_CONFIGW)buffer, sizeof(buffer), &needed),
                    "service query config");
        QUERY_SERVICE_CONFIGW *config = (QUERY_SERVICE_CONFIGW *)buffer;
        ok &= check(config->lpDisplayName && lstrcmpW(config->lpDisplayName, L"Bluetooth Support Service") == 0,
                    "service plain display name");
        memset(buffer, 0, sizeof(buffer));
        ok &= check(QueryServiceConfig2W(service, SERVICE_CONFIG_DESCRIPTION, buffer, sizeof(buffer), &needed),
                    "service query description");
        SERVICE_DESCRIPTIONW *description = (SERVICE_DESCRIPTIONW *)buffer;
        ok &= check(description->lpDescription && description->lpDescription[0] &&
                        description->lpDescription[0] != L'@',
                    "service plain description");
        CloseServiceHandle(service);
    }
    service = OpenServiceW(manager, L"KeyIso", SERVICE_QUERY_CONFIG);
    ok &= check(service != nullptr, "service open keyiso query config");
    if (service) {
        BYTE buffer[4096];
        DWORD needed = 0;
        ok &= check(QueryServiceConfigW(service, (LPQUERY_SERVICE_CONFIGW)buffer, sizeof(buffer), &needed),
                    "service query indirect display name");
        QUERY_SERVICE_CONFIGW *config = (QUERY_SERVICE_CONFIGW *)buffer;
        ok &= check(config->lpDisplayName && config->lpDisplayName[0], "service indirect display name nonempty");
        CloseServiceHandle(service);
    }
    CloseServiceHandle(manager);
    return ok;
}

static BOOL bthserv_rpc(void)
{
    handle_t binding = nullptr;
    DWORD error = local_rpc_bind(BthServ_c_ifspec, L"bthserv", L"BthServ", &binding);
    if (!check(error == 0, "bthserv bind"))
        return FALSE;
    BTHSERV_HANDLE client = nullptr;
    LONG result = -1;
    BTHSERV_CLIENT_ID id = {GetCurrentProcessId(), GetCurrentThreadId()};
    BOOL ok = TRUE;
    __try {
        error = BthServ_Open(binding, &client, &result, id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        error = __exception_code();
    }
    ok &= check(error == 0 && result == 0 && client != nullptr, "bthserv open");
    if (!client) {
        RpcBindingFree(&binding);
        return FALSE;
    }
    unsigned long long address = 0x112233445566ull, event = 0x1234, handle = 0;
    unsigned long needed = 0;
    BYTE dummy = 0;
    BLUETOOTH_AUTH_PARAMS params = {0};
    BTHSERV_AUTHENTICATION_REQUEST request = {0};
    request.authenticationMethod = BthServAuthenticationLegacy;
    request.ioCapability = BthServAuthenticationLegacy;
    request.authenticationRequirements = BthServAuthenticationLegacy;
    request.deviceInfo.name[0] = 'x';
    BYTE record[4] = {1, 2, 3, 4};
    __try {
        result = -1;
        error = BthServ_EnableDiscovery(client, &result, 1);
        ok &= check(error == 0, "bthserv enable discovery call") && check_value("bthserv enable discovery", result, 0);
        result = -1;
        error = BthServ_EnableDiscovery(client, &result, 1);
        ok &= check(error == 0, "bthserv duplicate discovery call") &&
              check_value("bthserv duplicate discovery", result, 0x80070057);
        result = -1;
        error = BthServ_EnableDiscovery(client, &result, 0);
        ok &= check(error == 0, "bthserv disable discovery call") &&
              check_value("bthserv disable discovery", result, 0);
        result = -1;
        error = BthServ_EnableDiscovery(client, &result, 0);
        ok &= check(error == 0, "bthserv extra disable call") &&
              check_value("bthserv extra disable", result, 0x80070057);
        result = -1;
        error = BthServ_EnableIncomingConnections(client, &result, 1);
        ok &= check(error == 0, "bthserv enable incoming call") &&
              check_value("bthserv enable incoming", result, 0);
        result = -1;
        error = BthServ_EnableIncomingConnections(client, &result, 0);
        ok &= check(error == 0, "bthserv disable incoming call") &&
              check_value("bthserv disable incoming", result, 0);
        result = -1;
        error = BthServ_RegisterAuthenticationEvent(client, &result, &address, event, &params);
        ok &= check(error == 0, "bthserv register authentication call") &&
              check_value("bthserv register authentication invalid event", result, 0x80070006);
        result = -1;
        error = BthServ_DeregisterAuthenticationEvent(client, &result, &address, event);
        ok &= check(error == 0, "bthserv deregister authentication call") &&
              check_value("bthserv deregister authentication missing", result, 0x80070490);
        BTHSERV_DEVICE_INFO wire = {sizeof(wire)};
        result = -1;
        error = BthServ_GetDeviceInfo(client, &result, BthServQueryCached, &address, &wire);
        ok &= check(error == 0, "bthserv get device info call") &&
              check_value("bthserv get device info result", result, 0x80070002);
        result = -1;
        error = BthServ_GetAuthRequest(client, &result, &request);
        ok &= check(error == 0, "bthserv get auth request call") &&
              check_value("bthserv get auth request", result, 0x80070490);
        result = -1;
        error = BthServ_GetDeviceList(client, &result, 0, 0, 0, &dummy, &needed);
        ok &= check(error == 0, "bthserv device list call") &&
              check_value("bthserv device list no radio", result, 0x80070006) &&
              check_value("bthserv device list needed", (LONG)needed, 0);
        result = -1;
        error = BthServ_GetDeviceList(client, &result, 1, 0, 0, &dummy, &needed);
        ok &= check(error == 0, "bthserv device list bad timeout call") &&
              check_value("bthserv device list bad timeout", result, 0x800700a0);
        result = -1;
        error = BthServ_UpdateService(client, &result, 0, &dummy, 0);
        ok &= check(error == 0, "bthserv update service call") &&
              check_value("bthserv update service short buffer", result, 0x8007007A);
        result = -1;
        error = BthServ_GetSdpRecord(client, &result, &address, BthServQueryCached, BthServQueryAny, 0, &dummy,
                                     &needed);
        ok &= check(error == 0, "bthserv get sdp record call") &&
              check_value("bthserv get sdp record no radio", result, 0x80070006);
        result = -1;
        error = BthServ_GetSdpRecord(client, &result, &address, BthServQueryLocal, BthServQueryAny, 0, &dummy,
                                     &needed);
        ok &= check(error == 0, "bthserv get sdp record bad kind call") &&
              check_value("bthserv get sdp record bad kind", result, 0x800700a0);
        result = -1;
        error = BthServ_SetSdpRecord(client, &result, 0, &dummy, &handle);
        ok &= check(error == 0, "bthserv set sdp record call") &&
              check_value("bthserv set sdp record empty", result, 0x800700a0);
        result = -1;
        error = BthServ_SetSdpRecord(client, &result, sizeof(record), record, &handle);
        ok &= check(error == 0, "bthserv set sdp record radio call") &&
              check_value("bthserv set sdp record no radio", result, 0x80070006);
        result = -1;
        error = BthServ_SetSdpRecordWithInfo(client, &result, 0, 0, 0, sizeof(record), record, &handle);
        ok &= check(error == 0, "bthserv set sdp record with info call") &&
              check_value("bthserv set sdp record with info no radio", result, 0x80070006);
        result = -1;
        error = BthServ_RemoveSdpRecord(client, &result, 1);
        ok &= check(error == 0, "bthserv remove sdp record call") &&
              check_value("bthserv remove sdp record missing", result, 0x800700a0);
        result = -1;
        error = BthServ_UninstallDevice(client, &result, (unsigned short (*)[62])L"AA:BB:CC:DD:EE:FF");
        ok &= check(error == 0, "bthserv uninstall device call") &&
              check_value("bthserv uninstall device unsupported", result, 0x80070032);
        result = -1;
        error = BthServ_EirGetRecords(client, &result, &address, BthServQueryAny, 0, &dummy, &needed);
        ok &= check(error == 0, "bthserv eir get call") &&
              check_value("bthserv eir get not implemented", result, 0x80070078);
        result = -1;
        error = BthServ_EirSetRecord(client, &result, sizeof(record), record, &handle);
        ok &= check(error == 0, "bthserv eir set call") &&
              check_value("bthserv eir set not implemented", result, 0x80070078);
        result = -1;
        error = BthServ_EirUpdateRecord(client, &result, sizeof(record), record, 1);
        ok &= check(error == 0, "bthserv eir update call") &&
              check_value("bthserv eir update not implemented", result, 0x80070078);
        result = -1;
        error = BthServ_EirRemoveRecord(client, &result, 1);
        ok &= check(error == 0, "bthserv eir remove call") &&
              check_value("bthserv eir remove not implemented", result, 0x80070078);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        char line[96];
        _snprintf(line, sizeof(line), "bthserv call raised 0x%08lx", (ULONG)__exception_code());
        ok &= check(FALSE, line);
    }
    GUID token = {0};
    unsigned short count = 0xFFFF;
    result = -1;
    __try {
        error = BthGatt_BluetoothGattGetServicesCount(binding, &token, 0, &count, &result);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        error = __exception_code();
    }
    ok &= check(error == 0, "bthgatt get services count call") &&
          check_value("bthgatt get services count no device", result, 0x80070006) &&
          check_value("bthgatt get services count count", count, 0);
    LONG closed = -1;
    __try {
        error = BthServ_Close(&client, &closed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        error = __exception_code();
    }
    ok &= check(error == 0 && closed == 0 && client == nullptr, "bthserv close");
    RpcBindingFree(&binding);
    return ok;
}

void mainCRTStartup(void)
{
    catalog_hash();
    service_query();
    bthserv_rpc();
    message(failures ? "FAIL u5-service-contracts\r\n" : "REGRESSION PASS u5-service-contracts\r\n");
    ExitProcess(failures ? 1 : 0);
}
