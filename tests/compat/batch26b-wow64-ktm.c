/* Each parent drives an enlistment and asks the opposite-bitness process to commit its transaction. */
#include <mime/ktm.h>
#include <mime/ntrtlsec.h>
#include <mime/win32/winbase.h>
#include "rtl.h"

DECLSPEC_IMPORT HANDLE WINAPI CreateTransactionManager(LPSECURITY_ATTRIBUTES, PCWSTR, DWORD, DWORD);
DECLSPEC_IMPORT BOOL WINAPI GetTransactionManagerId(HANDLE, GUID *);
DECLSPEC_IMPORT HANDLE WINAPI CreateResourceManager(LPSECURITY_ATTRIBUTES, GUID *, DWORD, HANDLE, PCWSTR);
DECLSPEC_IMPORT HANDLE WINAPI CreateTransaction(LPSECURITY_ATTRIBUTES, GUID *, DWORD, DWORD, DWORD, DWORD, PCWSTR);
DECLSPEC_IMPORT HANDLE WINAPI OpenTransaction(ACCESS_MASK, GUID *);
DECLSPEC_IMPORT BOOL WINAPI GetTransactionInformation(HANDLE, PDWORD, PDWORD, PDWORD, PDWORD, DWORD, PWSTR);
DECLSPEC_IMPORT HANDLE WINAPI CreateEnlistment(LPSECURITY_ATTRIBUTES, HANDLE, HANDLE, DWORD, DWORD, PVOID);
DECLSPEC_IMPORT BOOL WINAPI CommitTransactionAsync(HANDLE);
DECLSPEC_IMPORT BOOL WINAPI GetNotificationResourceManager(HANDLE, PVOID, ULONG, DWORD, PULONG);
DECLSPEC_IMPORT BOOL WINAPI GetNotificationResourceManagerAsync(HANDLE, PVOID, ULONG, PULONG, LPOVERLAPPED);
DECLSPEC_IMPORT BOOL WINAPI CommitComplete(HANDLE, PLARGE_INTEGER);
DECLSPEC_IMPORT BOOL WINAPI SetResourceManagerCompletionPort(HANDLE, HANDLE, ULONG_PTR);

typedef struct {
    PVOID Key;
    ULONG Code;
    LARGE_INTEGER Clock;
    ULONG ArgumentLength;
} NOTICE;
MIME_STATIC_ASSERT(sizeof(NOTICE) == (sizeof(void *) == 4 ? 24 : 32), "KTM notification size");

typedef BOOL (WINAPI *GET_TRANSACTION_ID)(HANDLE, GUID *);

static const WCHAR child_switch[] = L" --ktm-peer ";
static const WCHAR description[] = L"Batch 26B \x03A9";
static const WCHAR hex[] = L"0123456789abcdef";

static void message(const char *text)
{
    DWORD ignored;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, (DWORD)strlen(text), &ignored, nullptr);
}

static void close_handle(HANDLE h)
{
    if (h && h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
}

static BOOL launch_peer(const GUID *id)
{
    WCHAR path[1024], command[1100];
    DWORD len = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (len < 8 || len >= ARRAYSIZE(path))
        return FALSE;
    lstrcpyW(path + len - 8, sizeof(void *) == 4 ? L"-x64.exe" : L"-x86.exe");
    lstrcpyW(command, L"\"");
    lstrcatW(command, path);
    lstrcatW(command, L"\"");
    lstrcatW(command, child_switch);
    PWSTR tail = command + lstrlenW(command);
    const UCHAR *bytes = (const UCHAR *)id;
    for (ULONG i = 0; i < sizeof(*id); i++) {
        *tail++ = hex[bytes[i] >> 4];
        *tail++ = hex[bytes[i] & 15];
    }
    *tail = 0;

    STARTUPINFOW si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(path, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        return FALSE;
    DWORD exit_code = 1;
    DWORD wait = WaitForSingleObject(pi.hProcess, 10000);
    if (wait == WAIT_TIMEOUT)
        TerminateProcess(pi.hProcess, 1);
    BOOL ok = wait == WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess, &exit_code) && !exit_code;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return ok;
}

static BOOL peer(PCWSTR encoded)
{
    GUID id;
    UCHAR *bytes = (UCHAR *)&id;
    for (ULONG i = 0; i < sizeof(id); i++) {
        PCWSTR high = wcschr(hex, *encoded++);
        PCWSTR low = wcschr(hex, *encoded++);
        if (!high || !low || !*high || !*low)
            return FALSE;
        bytes[i] = (UCHAR)(((high - hex) << 4) | (low - hex));
    }

    HANDLE query = OpenTransaction(1, &id);
    if (query == INVALID_HANDLE_VALUE)
        return FALSE;
    WCHAR text[64];
    BOOL ok = GetTransactionInformation(query, nullptr, nullptr, nullptr, nullptr, ARRAYSIZE(text), text) &&
              !lstrcmpW(text, description) && NtCommitTransaction(query, FALSE) == STATUS_ACCESS_DENIED;
    CloseHandle(query);
    if (!ok)
        return FALSE;

    HANDLE tx = OpenTransaction(GENERIC_ALL, &id);
    ok = tx != INVALID_HANDLE_VALUE && CommitTransactionAsync(tx);
    close_handle(tx);
    return ok;
}

static BOOL pointer_failure(NTSTATUS status)
{
    return status == STATUS_ACCESS_VIOLATION || status == STATUS_IN_PAGE_ERROR;
}

#define CHECK(condition, description) do { \
    if (!(condition)) { message("FAIL " description "\r\n"); goto done; } \
} while (0)

void mainCRTStartup(void)
{
    PCWSTR args = GetCommandLineW();
    int len = lstrlenW(args);
    int suffix = ARRAYSIZE(child_switch) - 1 + 2 * sizeof(GUID);
    if (len >= suffix && !wcsncmp(args + len - suffix, child_switch, ARRAYSIZE(child_switch) - 1))
        ExitProcess(peer(args + len - 2 * sizeof(GUID)) ? 0 : 1);

    HANDLE tm = nullptr, rm = nullptr, tx = nullptr, enlistment = nullptr, port = nullptr;
    PVOID read_only = nullptr;
    BOOL ok = FALSE;
    GUID manager_id, resource_id, tx_id;
    PVOID key = (PVOID)(ULONG_PTR)0xf1309955u;
    LARGE_INTEGER poll = {};
    ULONG returned = 0;
    NOTICE notice = {};
    struct { NOTICE Notice; ULONG Canary; } async = {.Canary = 0xcafebabe};
    OVERLAPPED context = {};
    SECURITY_DESCRIPTOR sd = {.Revision = SECURITY_DESCRIPTOR_REVISION, .Control = SE_DACL_PRESENT};
    SECURITY_ATTRIBUTES security = {sizeof(security), &sd, FALSE};

    tm = CreateTransactionManager(nullptr, nullptr, 1, 0);
    CHECK(tm != INVALID_HANDLE_VALUE && GetTransactionManagerId(tm, &manager_id), "create volatile manager and query ID");
    resource_id = manager_id;
    resource_id.Data1 ^= 0x26b00000u;
    rm = CreateResourceManager(nullptr, &resource_id, 1, tm, L"WoW64 KTM resource manager");
    CHECK(rm != INVALID_HANDLE_VALUE, "create resource manager");
    tx = CreateTransaction(&security, nullptr, 0, 0, 0, 0, description);
    CHECK(tx != INVALID_HANDLE_VALUE, "create transaction with an absolute security descriptor");
    GET_TRANSACTION_ID get_id = (GET_TRANSACTION_ID)GetProcAddress(GetModuleHandleW(L"ktmw32.dll"), (LPCSTR)(ULONG_PTR)14);
    CHECK(get_id && get_id(tx, &tx_id), "query transaction ID by public ordinal");
    enlistment = CreateEnlistment(nullptr, rm, tx, 2 | 4 | 8, 0, key);
    CHECK(enlistment != INVALID_HANDLE_VALUE, "enlist resource manager");

    read_only = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY);
    CHECK(read_only, "allocate read-only result buffer");
    CHECK(pointer_failure(NtCreateTransaction(read_only, GENERIC_ALL, nullptr, nullptr, nullptr,
                                              0, 0, 0, nullptr, nullptr)), "reject a read-only handle result");
    CHECK(NtQueryInformationTransaction(tx, 99, &notice, sizeof(notice), nullptr) == STATUS_INVALID_INFO_CLASS,
          "reject an unsupported information class");
    CHECK(NtSetInformationResourceManager(rm, 1, &key, sizeof(key)) == STATUS_INFO_LENGTH_MISMATCH,
          "reject a short completion binding");
    CHECK(sizeof(void *) != 4 ||
          NtGetNotificationResourceManager(rm, &notice, 0xffffffffu, &poll, nullptr, 0, 0) == STATUS_ACCESS_VIOLATION,
          "reject a notification span outside x86 user bounds");
    CHECK(launch_peer(&tx_id), "opposite-bitness peer opens the same transaction and commits it");

    CHECK(NtGetNotificationResourceManager(rm, &notice, sizeof(notice) - 1, &poll, &returned, 0, 0) ==
              STATUS_BUFFER_TOO_SMALL && returned == sizeof(notice),
          "return the caller ABI's required size for a short notification buffer");
    CHECK(pointer_failure(NtGetNotificationResourceManager(rm, read_only, sizeof(notice), &poll, nullptr, 0, 0)),
          "reject a read-only notification buffer and leave the notification queued");
    CHECK(GetNotificationResourceManager(rm, &notice, sizeof(notice), 0, &returned) &&
          returned == sizeof(notice) && notice.Key == key && notice.Code == 2 && !notice.ArgumentLength,
          "receive the peer's prepare notification");

    port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
    ULONG_PTR completion_key = 0xe0527711u;
    CHECK(port && SetResourceManagerCompletionPort(rm, port, completion_key), "bind the resource manager to a completion port");
    CHECK(!GetNotificationResourceManagerAsync(rm, &async.Notice, sizeof(async.Notice), nullptr, &context) &&
          GetLastError() == ERROR_IO_PENDING, "submit a pending asynchronous notification");
    CHECK(NT_SUCCESS(NtPrepareComplete(enlistment, nullptr)), "complete prepare");
    ULONG_PTR received_key = 0;
    LPOVERLAPPED received_context = nullptr;
    CHECK(GetQueuedCompletionStatus(port, &returned, &received_key, &received_context, 5000) &&
          received_key == completion_key && received_context == &context && returned == sizeof(async.Notice) &&
          async.Notice.Key == key && async.Notice.Code == 4 && !async.Notice.ArgumentLength && async.Canary == 0xcafebabe,
          "receive the commit through IOCP with the correct ABI and no overwrite");
    CHECK(CommitComplete(enlistment, nullptr), "acknowledge commit");
    DWORD outcome = 0;
    CHECK(GetTransactionInformation(tx, &outcome, nullptr, nullptr, nullptr, 0, nullptr) && outcome == 2,
          "observe the committed outcome through the original handle");
    ok = TRUE;
done:
    close_handle(enlistment);
    close_handle(tx);
    close_handle(rm);
    close_handle(tm);
    close_handle(port);
    if (read_only)
        VirtualFree(read_only, 0, MEM_RELEASE);
    if (ok)
        message("REGRESSION PASS batch26b-wow64-ktm\r\n");
    ExitProcess(ok ? 0 : 1);
}
