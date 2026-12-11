#ifndef BATCH9C_TEST_ROOT_H
#define BATCH9C_TEST_ROOT_H

#include <mime/win32/shellapi.h>
#include <mime/win32/wincrypt.h>

/* Use only in the disposable Batch 9C profile. Each executable supplies
 * the names of its generated public DER fixtures in fixture_roots. */
static const WCHAR *const fixture_roots[];

static void root_error(const char *stage, DWORD error)
{
    char detail[] = " (0x00000000)\r\n";
    for (unsigned i = 0; i < 8; ++i)
        detail[11 - i] = "0123456789abcdef"[(error >> (4 * i)) & 15];
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, stage, lstrlenA(stage), nullptr, nullptr);
    WriteFile(output, detail, sizeof(detail) - 1, nullptr, nullptr);
}

static PCCERT_CONTEXT read_fixture_root(LPCWSTR path)
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return nullptr;
    BYTE der[8192];
    DWORD bytes = 0;
    DWORD error = ReadFile(file, der, sizeof(der), &bytes, nullptr) ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (error || !bytes || bytes == sizeof(der)) {
        SetLastError(error ? error : ERROR_INVALID_DATA);
        return nullptr;
    }
    return CertCreateCertificateContext(X509_ASN_ENCODING, der, bytes);
}

static HCERTSTORE open_machine_root(DWORD flags)
{
    return CertOpenStore(CERT_STORE_PROV_SYSTEM_REGISTRY_W, 0, 0,
                         CERT_SYSTEM_STORE_LOCAL_MACHINE | CERT_STORE_OPEN_EXISTING_FLAG | flags, L"ROOT");
}

static DWORD change_machine_root(PCCERT_CONTEXT cert, BOOL install)
{
    HCERTSTORE root = open_machine_root(0);
    if (!root)
        return GetLastError();
    DWORD error = ERROR_SUCCESS;
    if (install) {
        if (!CertAddCertificateContextToStore(root, cert, CERT_STORE_ADD_NEW, nullptr))
            error = GetLastError();
    } else {
        PCCERT_CONTEXT found = CertFindCertificateInStore(root, X509_ASN_ENCODING, 0, CERT_FIND_EXISTING, cert, nullptr);
        if (!found) {
            error = GetLastError();
        } else {
            BOOL same = found->cbCertEncoded == cert->cbCertEncoded;
            for (DWORD i = 0; same && i < cert->cbCertEncoded; ++i)
                same = found->pbCertEncoded[i] == cert->pbCertEncoded[i];
            if (!same) {
                CertFreeCertificateContext(found);
                error = ERROR_INVALID_DATA;
            } else if (!CertDeleteCertificateFromStore(found)) {
                error = GetLastError();
            }
        }
    }
    CertCloseStore(root, 0);
    return error;
}

static BOOL root_module_path(WCHAR path[1024])
{
    DWORD chars = GetModuleFileNameW(nullptr, path, 1024);
    return chars && chars < 1024;
}

/* Run explicitly in a fresh disposable profile to capture the access results
 * from the original fixture path. ADD_NEW avoids replacing an existing root. */
static DWORD probe_root_access(PCCERT_CONTEXT cert)
{
    HCERTSTORE store = open_machine_root(CERT_STORE_READONLY_FLAG);
    root_error("LocalMachine ROOT registry open for read", store ? ERROR_SUCCESS : GetLastError());
    if (store)
        CertCloseStore(store, 0);
    store = open_machine_root(0);
    root_error("LocalMachine ROOT registry open for write", store ? ERROR_SUCCESS : GetLastError());
    if (store)
        CertCloseStore(store, 0);
    store = CertOpenSystemStoreW(0, L"ROOT");
    root_error("CurrentUser logical ROOT open", store ? ERROR_SUCCESS : GetLastError());
    if (!store)
        return ERROR_SUCCESS;
    PCCERT_CONTEXT added = nullptr;
    BOOL ok = CertAddCertificateContextToStore(store, cert, CERT_STORE_ADD_NEW, &added);
    root_error("CurrentUser logical ROOT add", ok ? ERROR_SUCCESS : GetLastError());
    DWORD error = ERROR_SUCCESS;
    if (added) {
        if (!CertDeleteCertificateFromStore(added))
            error = GetLastError();
        root_error("CurrentUser logical ROOT delete", error);
    }
    CertCloseStore(store, 0);
    return error;
}

static void run_root_helper(DWORD count)
{
    static const WCHAR marker[] = L"--batch9c-root=";
    const WCHAR *args = GetCommandLineW();
    if (*args == L'"') {
        while (*++args && *args != L'"') {}
        if (*args)
            ++args;
    } else {
        while (*args && *args != L' ' && *args != L'\t')
            ++args;
    }
    while (*args == L' ' || *args == L'\t')
        ++args;
    for (const WCHAR *prefix = marker; *prefix; ++prefix)
        if (*args++ != *prefix)
            return;
    BOOL probe = args[0] == L'?' && !args[1];
    if (!probe && ((args[0] != L'+' && args[0] != L'-') || args[1] < L'0' ||
                   (DWORD)(args[1] - L'0') >= count || args[2]))
        ExitProcess(ERROR_INVALID_PARAMETER);
    WCHAR path[1024];
    if (!root_module_path(path))
        ExitProcess(GetLastError());
    WCHAR *name = path + lstrlenW(path);
    while (name > path && name[-1] != L'\\')
        --name;
    LPCWSTR fixture = fixture_roots[probe ? 0 : args[1] - L'0'];
    if ((name - path) + lstrlenW(fixture) >= ARRAYSIZE(path))
        ExitProcess(ERROR_FILENAME_EXCED_RANGE);
    lstrcpyW(name, fixture);
    PCCERT_CONTEXT cert = read_fixture_root(path);
    if (!cert)
        ExitProcess(GetLastError());
    DWORD error = probe ? probe_root_access(cert) : change_machine_root(cert, args[0] == L'+');
    CertFreeCertificateContext(cert);
    ExitProcess(error);
}

static BOOL fixture_root(DWORD index, BOOL install)
{
    WCHAR path[1024], args[] = L"--batch9c-root=+0";
    args[ARRAYSIZE(args) - 3] = install ? L'+' : L'-';
    args[ARRAYSIZE(args) - 2] += (WCHAR)index;
    if (!root_module_path(path)) {
        root_error("GetModuleFileNameW for root helper", GetLastError());
        return FALSE;
    }
    HMODULE shell = LoadLibraryW(L"shell32.dll");
    typedef BOOL (WINAPI *execute_fn)(SHELLEXECUTEINFOW *);
    execute_fn execute = shell ? (execute_fn)GetProcAddress(shell, "ShellExecuteExW") : nullptr;
    SHELLEXECUTEINFOW launch = {sizeof(launch)};
    launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    launch.lpVerb = L"runas";
    launch.lpFile = path;
    launch.lpParameters = args;
    launch.nShow = SW_HIDE;
    DWORD error = ERROR_SUCCESS;
    if (!execute || !execute(&launch)) {
        error = GetLastError();
        root_error("ShellExecuteExW for root helper", error);
    } else if (!launch.hProcess) {
        error = ERROR_INVALID_HANDLE;
    } else {
        DWORD wait = WaitForSingleObject(launch.hProcess, 30000);
        if (wait != WAIT_OBJECT_0)
            error = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
        else if (!GetExitCodeProcess(launch.hProcess, &error))
            error = GetLastError();
        CloseHandle(launch.hProcess);
    }
    if (shell)
        FreeLibrary(shell);
    if (error) {
        root_error(install ? "Install controlled machine ROOT" : "Remove controlled machine ROOT", error);
        return FALSE;
    }
    /* The parent may already have cached the default chain stores. */
    if (!CertResyncCertificateChainEngine(HCCE_CURRENT_USER))
        root_error("CertResyncCertificateChainEngine", GetLastError());
    return TRUE;
}

#endif
