#include "cryptsvc_private.h"
#include "cryptsvc/cryptsvc.h"
#include "root_catalog.h"
#include <mime/root_store.h>
#include "../lib/localrpc/caller.h"

WINBASEAPI BOOL WINAPI ConvertSidToStringSidW(PSID sid, LPWSTR *text);
WINBASEAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR, DWORD, PSECURITY_DESCRIPTOR *, PULONG);
WINBASEAPI BOOL WINAPI ConvertSecurityDescriptorToStringSecurityDescriptorW(PSECURITY_DESCRIPTOR, DWORD, DWORD, LPWSTR *, PULONG);
WINBASEAPI LSTATUS WINAPI RegGetKeySecurity(HKEY, DWORD, PSECURITY_DESCRIPTOR, LPDWORD);

#define ERROR_RETRY 1237L
#define USER_ROOT L"Software\\Microsoft\\SystemCertificates\\Root"
#define SERVICE_SID L"S-1-5-80-242729624-280608522-2219052887-3187409060-2225943459"
#define PROTECTION (1 | 4 | 16) /* owner, DACL, mandatory label */
static SRWLOCK init_lock = SRWLOCK_INIT;

void *WINAPI MIDL_user_allocate(size_t size) { return LocalAlloc(LMEM_FIXED, size); }
void WINAPI MIDL_user_free(void *p) { LocalFree(p); }

/* Match the opened parent object before creating anything with service rights. */
static DWORD check_parent(HKEY parent, const WCHAR *sid)
{
    struct { ULONG bytes; WCHAR name[512]; } info;
    ULONG returned;
    NTSTATUS status = NtQueryKey(parent, 3, &info, sizeof(info), &returned);
    if (status < 0)
        return RtlNtStatusToDosError(status);
    WCHAR expected[512];
    int length = _snwprintf(expected, RTL_NUMBER_OF(expected), L"\\REGISTRY\\USER\\%ls\\" USER_ROOT, sid);
    return length >= 0 && info.bytes == (ULONG)length * sizeof(WCHAR) &&
           !_wcsnicmp(info.name, expected, length) ? ERROR_SUCCESS : ERROR_ACCESS_DENIED;
}

static DWORD check_protection(HKEY key, PSECURITY_DESCRIPTOR expected)
{
    BYTE actual[2048];
    DWORD size = sizeof(actual);
    DWORD error = RegGetKeySecurity(key, PROTECTION, actual, &size);
    WCHAR *want = nullptr, *found = nullptr;
    if (!error && (!ConvertSecurityDescriptorToStringSecurityDescriptorW(expected, 1, PROTECTION, &want, nullptr) ||
                   !ConvertSecurityDescriptorToStringSecurityDescriptorW(actual, 1, PROTECTION, &found, nullptr)))
        error = GetLastError();
    if (!error && (!wcsstr(want, L"(ML;") || wcscmp(want, found)))
        error = ERROR_ACCESS_DENIED;
    LocalFree(want);
    LocalFree(found);
    return error;
}

/* Validate the complete existing value before reporting initialization success. */
static DWORD existing_catalog(HKEY key)
{
    DWORD type, size = 0;
    DWORD error = RegQueryValueExW(key, L"Certificates", nullptr, &type, nullptr, &size);
    if (error)
        return error;
    if (type != REG_BINARY || size < B19_ROOT_HEADER_SIZE ||
        size > B19_ROOT_HEADER_SIZE + B19_ROOTS_MAX * B19_ROOT_HASH_SIZE)
        return ERROR_INVALID_DATA;
    BYTE *catalog = HeapAlloc(GetProcessHeap(), 0, size);
    if (!catalog)
        return ERROR_NOT_ENOUGH_MEMORY;
    error = RegGetValueW(key, nullptr, L"Certificates", RRF_RT_REG_BINARY, nullptr, catalog, &size);
    if (!error) {
        BYTE hash[B19_ROOT_HASH_SIZE] = {};
        BOOL present;
        error = b19_roots_catalog_contains(catalog, size, hash, &present);
    }
    HeapFree(GetProcessHeap(), 0, catalog);
    return error;
}

static DWORD publish_catalog(handle_t binding, HKEY parent, PSECURITY_DESCRIPTOR sd, DWORD sd_size)
{
    if (RpcImpersonateClient(binding))
        return ERROR_ACCESS_DENIED;
    BYTE *catalog = nullptr;
    DWORD size = 0;
    HANDLE changed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD error = changed ? RegNotifyChangeKeyValue(parent, TRUE, 0x1000000f, changed, TRUE) : GetLastError();
    if (!error) {
        HCERTSTORE store = CertOpenStore(MIME_PHYSICAL_ROOT_PROVIDER, 0, 0, CERT_STORE_READONLY_FLAG, parent);
        if (!store)
            error = GetLastError();
        else {
            error = b19_roots_build_catalog(store, &catalog, &size);
            CertCloseStore(store, 0);
        }
    }
    if (!error && WaitForSingleObject(changed, 0) != WAIT_TIMEOUT)
        error = ERROR_RETRY;
    if (!error) {
        DWORD total = sizeof(MimeRootStoreCreate) + sd_size + size;
        MimeRootStoreCreate *request = HeapAlloc(GetProcessHeap(), 0, total);
        if (!request) {
            error = ERROR_NOT_ENOUGH_MEMORY;
        } else {
            request->security_bytes = sd_size;
            request->catalog_bytes = size;
            memcpy(request->data, sd, sd_size);
            memcpy(request->data + sd_size, catalog, size);
            NTSTATUS status = NtSetInformationKey(parent, MIME_KEY_CREATE_PROTECTED_ROOTS, request, total);
            error = status == STATUS_RETRY ? ERROR_RETRY : status < 0 ? RtlNtStatusToDosError(status) : ERROR_SUCCESS;
            HeapFree(GetProcessHeap(), 0, request);
        }
    }
    if (changed)
        CloseHandle(changed);
    if (catalog)
        HeapFree(GetProcessHeap(), 0, catalog);
    return RpcRevertToSelfEx(binding) ? ERROR_ACCESS_DENIED : error;
}

static DWORD initialize_roots(handle_t binding)
{
    LOCAL_RPC_CALLER caller;
    if (local_rpc_caller(binding, &caller) || RpcImpersonateClient(binding))
        return ERROR_ACCESS_DENIED;
    HKEY hive = nullptr, parent = nullptr, key = nullptr;
    WCHAR *sid = nullptr, sddl[384];
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD sd_size = 0;
    AcquireSRWLockExclusive(&init_lock);
    DWORD error = ConvertSidToStringSidW(caller.sid, &sid) ? ERROR_SUCCESS : GetLastError();
    if (!error)
        error = RegOpenKeyExW(HKEY_USERS, sid, 0, KEY_READ | KEY_CREATE_SUB_KEY, &hive);
    if (!error)
        error = RegCreateKeyExW(hive, USER_ROOT, 0, nullptr, 0, KEY_READ | KEY_CREATE_SUB_KEY, nullptr, &parent, nullptr);
    if (!error)
        error = check_parent(parent, sid);
    if (RpcRevertToSelfEx(binding))
        error = ERROR_ACCESS_DENIED;
    if (!error) {
        _snwprintf(sddl, RTL_NUMBER_OF(sddl),
                   L"O:" SERVICE_SID L"D:PAI(A;;KA;;;" SERVICE_SID L")(A;;KR;;;%ls)S:PAI(ML;;NW;;;HI)", sid);
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, 1, &sd, &sd_size))
            error = GetLastError();
    }
    if (!error) {
        error = RegOpenKeyExW(parent, L"ProtectedRoots", REG_OPTION_OPEN_LINK, KEY_QUERY_VALUE | READ_CONTROL, &key);
        if (!error) {
            error = check_protection(key, sd);
            if (!error)
                error = existing_catalog(key);
        } else if (error == ERROR_FILE_NOT_FOUND) {
            error = publish_catalog(binding, parent, sd, sd_size);
        }
    }
    if (!error)
        error = RegFlushKey(parent);
    if (key) RegCloseKey(key);
    if (parent) RegCloseKey(parent);
    if (hive) RegCloseKey(hive);
    LocalFree(sd);
    LocalFree(sid);
    ReleaseSRWLockExclusive(&init_lock);
    return error;
}

typedef DWORD(WINAPI *SRV_PROTECT)(handle_t h, DWORD id, DWORD flags, LPCWSTR in, BYTE *data, DWORD size,
                                   BYTE **out, DWORD *out_size, void *(WINAPI *alloc)(size_t),
                                   void(WINAPI *free)(void *));

#define CERT_PROT_INIT_ROOTS 1
#define CERT_PROT_REGISTER_NOTIFICATION 1002

/*
 * like cryptsvc.dll of windows 26300, the functions below 1000 go to crypt32's own server side: the roots of the
 * machine, the protected roots and the auto update of AuthRoot. functions above 1000 have no answer: the notification
 * of a change of the roots, as the roots of mime change only by the caller's hand, and the url cache, which is not
 * here.
 */
unsigned long WINAPI keysvc_SSCertProtectFunction_s(handle_t h, unsigned long id, unsigned long flags,
                                                    unsigned short *name, byte *data, unsigned long bytes,
                                                    byte **output, unsigned long *size)
{
    static SRV_PROTECT srv;
    *output = nullptr;
    *size = 0;
    if (id == CERT_PROT_INIT_ROOTS) {
        if (flags || bytes || (name && *name))
            return ERROR_INVALID_PARAMETER;
        return initialize_roots(h);
    }
    if (id >= 1000)
        return ERROR_CALL_NOT_IMPLEMENTED;
    if (!srv) {
        HMODULE crypt32 = LoadLibraryW(L"crypt32.dll");
        srv = crypt32 ? (SRV_PROTECT)GetProcAddress(crypt32, "I_CertSrvProtectFunction") : nullptr;
        if (!srv)
            return GetLastError();
    }
    return srv(h, id, flags, (LPCWSTR)name, data, bytes, output, (DWORD *)size, MIDL_user_allocate,
               MIDL_user_free);
}
