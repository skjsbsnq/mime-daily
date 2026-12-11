#include <mime/win32/winbase.h>
#include <mime/win32/objbase.h>
#include <mime/ntrtlsec.h>

DECLSPEC_IMPORT BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(PCWSTR, DWORD, PVOID *, DWORD *);
DECLSPEC_IMPORT BOOL WINAPI SetKernelObjectSecurity(HANDLE, DWORD, PVOID);

static const CLSID late_class = {0x7A4B1159, 0x3344, 0x4556, {0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x10}};
static const CLSID absent_class = {0x7A4B1159, 0x3344, 0x4556, {0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x11}};
static const CLSID opposite_class = {0x7A4B1159, 0x3344, 0x4556, {0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x12}};
static const WCHAR late_key[] = L"Software\\Classes\\CLSID\\{7A4B1159-3344-4556-8899-AABBCCDDEE10}\\LocalServer32";
static const WCHAR absent_key[] = L"Software\\Classes\\CLSID\\{7A4B1159-3344-4556-8899-AABBCCDDEE11}\\LocalServer32";
static const WCHAR opposite_key[] = L"Software\\Classes\\CLSID\\{7A4B1159-3344-4556-8899-AABBCCDDEE12}\\LocalServer32";
static LONG refs = 1;
static unsigned failures;

static void check(BOOL passed, const char *description)
{
    char line[320];
    int length = _snprintf(line, sizeof(line), "%s %s\r\n", passed ? "PASS" : "FAIL", description);
    if (length > 0)
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, length, nullptr, nullptr);
    failures += !passed;
}

static ULONG STDMETHODCALLTYPE add_ref(IClassFactory *self)
{
    return InterlockedIncrement(&refs);
}

static ULONG STDMETHODCALLTYPE release(IClassFactory *self)
{
    return InterlockedDecrement(&refs);
}

static HRESULT STDMETHODCALLTYPE query(IClassFactory *self, REFIID iid, void **out)
{
    *out = nullptr;
    if (!IsEqualIID(iid, &IID_IClassFactory) && !IsEqualIID(iid, &IID_IUnknown))
        return E_NOINTERFACE;
    *out = self;
    add_ref(self);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE create(IClassFactory *self, IUnknown *outer, REFIID iid, void **out)
{
    *out = nullptr;
    return E_ABORT;
}

static HRESULT STDMETHODCALLTYPE lock(IClassFactory *self, BOOL lock_server)
{
    if (!lock_server)
        return S_OK;
    PVOID sd;
    /* Deny PROCESS_QUERY_LIMITED_INFORMATION on this fixture process. */
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(D;;0x1000;;;WD)(A;;GA;;;WD)", 1, &sd, nullptr))
        return E_FAIL;
    BOOL changed = SetKernelObjectSecurity(GetCurrentProcess(), DACL_SECURITY_INFORMATION, sd);
    LocalFree(sd);
    if (!changed)
        return E_FAIL;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId());
    if (!process)
        return GetLastError() == ERROR_ACCESS_DENIED ? S_OK : E_FAIL;
    CloseHandle(process);
    return E_FAIL;
}

static const IClassFactoryVtbl factory_vtbl = {query, add_ref, release, create, lock};
static IClassFactory factory = {&factory_vtbl};

static BOOL make_command(WCHAR *command, DWORD capacity, LPCWSTR argument)
{
    WCHAR image[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, image, MAX_PATH);
    return length && length < MAX_PATH && _snwprintf(command, capacity, L"\"%ls\" %ls", image, argument) > 0;
}

static LSTATUS set_command(LPCWSTR path, REGSAM view, LPCWSTR command)
{
    HKEY key;
    LSTATUS status = RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, 0, KEY_SET_VALUE | view, nullptr, &key, nullptr);
    if (status)
        return status;
    status = RegSetValueExW(key, nullptr, 0, REG_SZ, (const BYTE *)command, (lstrlenW(command) + 1) * sizeof(WCHAR));
    RegCloseKey(key);
    return status;
}

static BOOL register_command(LPCWSTR path, LPCWSTR argument)
{
    WCHAR command[MAX_PATH + 32];
    return make_command(command, RTL_NUMBER_OF(command), argument) && !set_command(path, 0, command);
}

static void server(REFCLSID clsid, LPCWSTR event)
{
    HANDLE done = OpenEventW(SYNCHRONIZE, FALSE, event);
    if (!done || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
        ExitProcess(3);
    DWORD cookie;
    HRESULT hr = CoRegisterClassObject(clsid, (IUnknown *)&factory, CLSCTX_LOCAL_SERVER, REGCLS_MULTIPLEUSE,
                                       &cookie);
    if (SUCCEEDED(hr)) {
        WaitForSingleObject(done, 8000);
        CoRevokeClassObject(cookie);
    }
    CloseHandle(done);
    CoUninitialize();
    ExitProcess(FAILED(hr) ? 4 : 0);
}

static void opposite_view(void)
{
    static const WCHAR event[] = L"Local\\MimeBatch9ComOppositeDone";
    const BOOL caller32 = sizeof(void *) == 4;
    WCHAR image[MAX_PATH], command[MAX_PATH + 32];
    DWORD length = GetModuleFileNameW(nullptr, image, RTL_NUMBER_OF(image));
    const WCHAR *suffix = caller32 ? L"-x86.exe" : L"-x64.exe";
    if (!length || length >= RTL_NUMBER_OF(image) || length < 8 || _wcsicmp(image + length - 8, suffix)) {
        check(FALSE, "locate the opposite-bitness fixture executable");
        return;
    }
    wcscpy(image + length - 8, caller32 ? L"-x64.exe" : L"-x86.exe");
    _snwprintf(command, RTL_NUMBER_OF(command), L"\"%ls\" --opposite", image);

    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, event);
    REGSAM view = caller32 ? KEY_WOW64_64KEY : KEY_WOW64_32KEY;
    BOOL installed = done && !set_command(opposite_key, view, command);
    HKEY key;
    LSTATUS default_status = RegOpenKeyExW(HKEY_CURRENT_USER, opposite_key, 0, KEY_READ, &key);
    if (!default_status)
        RegCloseKey(key);
    BOOL absent = default_status == ERROR_FILE_NOT_FOUND || default_status == ERROR_PATH_NOT_FOUND;
    check(installed && absent, "install server command only in the requested view");
    if (installed && absent) {
        DWORD context = CLSCTX_LOCAL_SERVER | (caller32 ? CLSCTX_ACTIVATE_64_BIT_SERVER : CLSCTX_ACTIVATE_32_BIT_SERVER);
        IClassFactory *remote = nullptr;
        HRESULT hr = CoGetClassObject(&opposite_class, context, nullptr, &IID_IClassFactory, (void **)&remote);
        check(hr == S_OK && remote, "launch the server registered only in the opposite view");
        if (remote) {
            hr = remote->lpVtbl->LockServer(remote, TRUE);
            check(hr == S_OK, "deny process-query access in the running server");
            remote->lpVtbl->Release(remote);
            remote = nullptr;
            if (hr == S_OK) {
                check(!RegDeleteKeyExW(HKEY_CURRENT_USER, opposite_key, view, 0), "remove the fixture launch command");
                hr = CoGetClassObject(&opposite_class, context, nullptr, &IID_IClassFactory, (void **)&remote);
                check(hr == S_OK && remote, "find the registered factory with process-query access denied");
                if (remote)
                    remote->lpVtbl->Release(remote);
            }
        }
    }
    RegDeleteKeyExW(HKEY_CURRENT_USER, opposite_key, view, 0);
    if (done) {
        SetEvent(done);
        CloseHandle(done);
    }
}

void mainCRTStartup(void)
{
    LPCWSTR command = GetCommandLineW();
    if (wcsstr(command, L" --retire"))
        ExitProcess(0);
    if (wcsstr(command, L" --opposite"))
        server(&opposite_class, L"Local\\MimeBatch9ComOppositeDone");
    if (wcsstr(command, L" --registrant")) {
        Sleep(1300);
        server(&late_class, L"Local\\MimeBatch9ComLaunchDone");
    }
    if (wcsstr(command, L" --launcher")) {
        WCHAR line[MAX_PATH + 32];
        STARTUPINFOW startup = {sizeof(startup)};
        PROCESS_INFORMATION child;
        if (!make_command(line, RTL_NUMBER_OF(line), L"--registrant") ||
            !CreateProcessW(nullptr, line, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child))
            ExitProcess(2);
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
        ExitProcess(0);
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, L"Local\\MimeBatch9ComLaunchDone");
    check(SUCCEEDED(hr) && done, "initialize local COM activation test");
    if (FAILED(hr) || !done)
        ExitProcess(1);
    BOOL configured = register_command(late_key, L"--launcher") && register_command(absent_key, L"--retire");
    check(configured, "register isolated local-server command lines");
    if (configured) {
        IClassFactory *remote = nullptr;
        hr = CoGetClassObject(&late_class, CLSCTX_LOCAL_SERVER, nullptr, &IID_IClassFactory, (void **)&remote);
        check(SUCCEEDED(hr) && remote, "activation waits for the separate registrant after the launcher exits");
        if (remote) {
            void *instance = nullptr;
            hr = remote->lpVtbl->CreateInstance(remote, nullptr, &IID_IUnknown, &instance);
            check(hr == E_ABORT && !instance, "forwarded invocation reached the separate process");
            remote->lpVtbl->Release(remote);
        }
        SetEvent(done);

        ULONGLONG start = GetTickCount64();
        remote = nullptr;
        hr = CoGetClassObject(&absent_class, CLSCTX_LOCAL_SERVER, nullptr, &IID_IClassFactory, (void **)&remote);
        ULONGLONG elapsed = GetTickCount64() - start;
        char duration[80];
        _snprintf(duration, sizeof(duration), "Observed post-exit wait: %llu ms\r\n", elapsed);
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), duration, lstrlenA(duration), nullptr, nullptr);
        check(hr == (HRESULT)0x80080005L && !remote && elapsed >= 29900 && elapsed < 34000,
              "an exited launcher without a registrant returns within the 30-second monotonic grace window");
    }
    CloseHandle(done);
    RegDeleteKeyW(HKEY_CURRENT_USER, absent_key);
    RegDeleteKeyW(HKEY_CURRENT_USER, late_key);
    opposite_view();
    CoUninitialize();
    check(!failures, "BATCH9F COM LAUNCH REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
