/* Native 64-bit fixture. Reopen the manager after its decision, before the RM acknowledges it. */
#include <mime/ntapi.h>
#include <mime/win32/winbase.h>
#include "rtl.h"

NTSYSCALLAPI NTSTATUS NTAPI NtCreateTransactionManager(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PUNICODE_STRING, ULONG, ULONG);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenTransactionManager(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PUNICODE_STRING, GUID *, ULONG);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateResourceManager(PHANDLE, ACCESS_MASK, HANDLE, GUID *, POBJECT_ATTRIBUTES, ULONG, PUNICODE_STRING);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenResourceManager(PHANDLE, ACCESS_MASK, HANDLE, GUID *, POBJECT_ATTRIBUTES);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateTransaction(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, GUID *, HANDLE, ULONG, ULONG, ULONG, PLARGE_INTEGER, PUNICODE_STRING);
NTSYSCALLAPI NTSTATUS NTAPI NtCreateEnlistment(PHANDLE, ACCESS_MASK, HANDLE, HANDLE, POBJECT_ATTRIBUTES, ULONG, ULONG, PVOID);
NTSYSCALLAPI NTSTATUS NTAPI NtOpenEnlistment(PHANDLE, ACCESS_MASK, HANDLE, GUID *, POBJECT_ATTRIBUTES);
NTSYSCALLAPI NTSTATUS NTAPI NtQueryInformationEnlistment(HANDLE, ULONG, PVOID, ULONG, PULONG);
NTSYSCALLAPI NTSTATUS NTAPI NtSetInformationEnlistment(HANDLE, ULONG, PVOID, ULONG);
NTSYSCALLAPI NTSTATUS NTAPI NtCommitTransaction(HANDLE, BOOLEAN);
NTSYSCALLAPI NTSTATUS NTAPI NtRollbackTransaction(HANDLE, BOOLEAN);
NTSYSCALLAPI NTSTATUS NTAPI NtPrepareComplete(HANDLE, PLARGE_INTEGER);
NTSYSCALLAPI NTSTATUS NTAPI NtCommitComplete(HANDLE, PLARGE_INTEGER);
NTSYSCALLAPI NTSTATUS NTAPI NtRollbackComplete(HANDLE, PLARGE_INTEGER);
NTSYSCALLAPI NTSTATUS NTAPI NtRecoverResourceManager(HANDLE);
NTSYSCALLAPI NTSTATUS NTAPI NtRecoverEnlistment(HANDLE, PVOID);
NTSYSCALLAPI NTSTATUS NTAPI NtGetNotificationResourceManager(HANDLE, PVOID, ULONG, PLARGE_INTEGER, PULONG, ULONG, ULONG_PTR);

typedef struct {
    PVOID Key;
    ULONG Code;
    LARGE_INTEGER Clock;
    ULONG Bytes;
    ULONG Pad;
    GUID Enlistment, Transaction;
} NOTICE;

static const char *phase;

static void output(const char *message)
{
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), message, (DWORD)strlen(message), &written, nullptr);
}

static void begin_phase(const char *name)
{
    char message[128];
    phase = name;
    _snprintf(message, sizeof(message), "batch26b-journal %s\r\n", phase);
    output(message);
}

static BOOL check_status(const char *operation, NTSTATUS status, NTSTATUS expected, BOOL allow_success)
{
    if (allow_success ? NT_SUCCESS(status) : status == expected)
        return TRUE;
    char message[256];
    if (allow_success)
        _snprintf(message, sizeof(message), "FAIL %s: %s returned NTSTATUS 0x%08lx, expected NT_SUCCESS\r\n",
                  phase, operation, (ULONG)status);
    else
        _snprintf(message, sizeof(message), "FAIL %s: %s returned NTSTATUS 0x%08lx, expected 0x%08lx\r\n",
                  phase, operation, (ULONG)status, (ULONG)expected);
    output(message);
    return FALSE;
}

static BOOL check_value(const char *operation, ULONGLONG actual, ULONGLONG expected)
{
    if (actual == expected)
        return TRUE;
    char message[256];
    _snprintf(message, sizeof(message), "FAIL %s: %s got 0x%llx, expected 0x%llx\r\n",
              phase, operation, actual, expected);
    output(message);
    return FALSE;
}

static BOOL check_win32(const char *operation, BOOL ok)
{
    if (ok)
        return TRUE;
    DWORD error = GetLastError();
    char message[192];
    _snprintf(message, sizeof(message), "FAIL %s: %s failed, Win32 error %lu\r\n", phase, operation, error);
    output(message);
    return FALSE;
}

#define EXPECT_STATUS(call, expected) check_status(#call, (call), (expected), FALSE)
#define EXPECT_SUCCESS(call) check_status(#call, (call), STATUS_SUCCESS, TRUE)

static BOOL receive(HANDLE rm, ULONG code, PVOID key, const GUID *en, const GUID *tx)
{
    NOTICE notice = {};
    LARGE_INTEGER poll = {};
    ULONG bytes = 0;
    char operation[80];
    _snprintf(operation, sizeof(operation), "NtGetNotificationResourceManager for code 0x%lx", code);
    if (!check_status(operation, NtGetNotificationResourceManager(rm, &notice, sizeof(notice), &poll, &bytes, 0, 0),
                      STATUS_SUCCESS, FALSE) ||
        !check_value("notification code", notice.Code, code) ||
        !check_value("notification key", (ULONG_PTR)notice.Key, (ULONG_PTR)key))
        return FALSE;
    if (!en)
        return TRUE;
    if (!check_value("recovery argument size", notice.Bytes, 2 * sizeof(GUID)))
        return FALSE;
    if (memcmp(en, &notice.Enlistment, sizeof(GUID)) || memcmp(tx, &notice.Transaction, sizeof(GUID))) {
        output("FAIL recovery notification contains the wrong enlistment or transaction GUID\r\n");
        return FALSE;
    }
    return TRUE;
}

static BOOL close_handle(HANDLE *handle, const char *operation)
{
    if (*handle && !check_status(operation, NtClose(*handle), STATUS_SUCCESS, FALSE))
        return FALSE;
    *handle = nullptr;
    return TRUE;
}

static BOOL decision(PUNICODE_STRING path, BOOL commit)
{
    HANDLE tm = nullptr, rm = nullptr, tx = nullptr, en = nullptr;
    GUID rm_id = {.Data1 = commit + 100}, tx_id = {.Data1 = commit + 200}, ids[3];
    ULONG recovery = 0xcafed00d, copy = 0, length;
    PVOID key = (PVOID)(ULONG_PTR)51;
    BOOL ok = FALSE;
    begin_phase(commit ? "commit decision" : "rollback decision");
    if (!EXPECT_STATUS(NtCreateTransactionManager(&tm, GENERIC_ALL, nullptr, path, 0, 0), STATUS_SUCCESS) ||
        !EXPECT_STATUS(NtCreateResourceManager(&rm, GENERIC_ALL, tm, &rm_id, nullptr, 0, nullptr), STATUS_SUCCESS) ||
        !EXPECT_STATUS(NtCreateTransaction(&tx, GENERIC_ALL, nullptr, &tx_id, tm, 0, 0, 0, nullptr, nullptr), STATUS_SUCCESS) ||
        !EXPECT_STATUS(NtCreateEnlistment(&en, GENERIC_ALL, rm, tx, nullptr, 0, 2 | 4 | 8, key), STATUS_SUCCESS) ||
        !EXPECT_STATUS(NtSetInformationEnlistment(en, 1, &recovery, sizeof(recovery)), STATUS_SUCCESS) ||
        !EXPECT_STATUS(NtQueryInformationEnlistment(en, 0, ids, sizeof(ids), &length), STATUS_SUCCESS))
        goto done;
    if (commit) {
        if (!EXPECT_STATUS(NtCommitTransaction(tx, FALSE), STATUS_PENDING) || !receive(rm, 2, key, nullptr, nullptr) ||
            !EXPECT_SUCCESS(NtPrepareComplete(en, nullptr)) || !receive(rm, 4, key, nullptr, nullptr) ||
            !EXPECT_STATUS(NtRollbackTransaction(tx, FALSE), (NTSTATUS)0xc0190016))
            goto done;
    } else if (!EXPECT_SUCCESS(NtRollbackTransaction(tx, FALSE)) || !receive(rm, 8, key, nullptr, nullptr) ||
               !EXPECT_STATUS(NtCommitTransaction(tx, FALSE), (NTSTATUS)0xc0190015)) {
        goto done;
    }
    if (!close_handle(&tm, "close manager") || !close_handle(&en, "close enlistment") ||
        !close_handle(&tx, "close transaction") || !close_handle(&rm, "close resource manager"))
        goto done;
    begin_phase(commit ? "recover unacknowledged commit" : "recover unacknowledged rollback");
    if (!EXPECT_STATUS(NtOpenTransactionManager(&tm, GENERIC_ALL, nullptr, path, nullptr, 0), STATUS_SUCCESS) ||
        !EXPECT_STATUS(NtOpenResourceManager(&rm, GENERIC_ALL, tm, &rm_id, nullptr), STATUS_SUCCESS) ||
        !EXPECT_SUCCESS(NtRecoverResourceManager(rm)) ||
        !receive(rm, 0x100, nullptr, &ids[0], &tx_id) || !receive(rm, 0x2000, nullptr, nullptr, nullptr) ||
        !EXPECT_STATUS(NtOpenEnlistment(&en, GENERIC_ALL, rm, &ids[0], nullptr), STATUS_SUCCESS) ||
        !EXPECT_STATUS(NtQueryInformationEnlistment(en, 1, &copy, sizeof(copy), &length), STATUS_SUCCESS) ||
        !check_value("recovery information length", length, sizeof(copy)) ||
        !check_value("recovery information value", copy, recovery) ||
        !EXPECT_SUCCESS(NtRecoverEnlistment(en, key)) ||
        !receive(rm, commit ? 4 : 8, key, nullptr, nullptr))
        goto done;
    if (!(commit ? EXPECT_SUCCESS(NtCommitComplete(en, nullptr)) : EXPECT_SUCCESS(NtRollbackComplete(en, nullptr))))
        goto done;
    if (!close_handle(&tm, "close manager") || !close_handle(&en, "close enlistment") ||
        !close_handle(&rm, "close resource manager"))
        goto done;
    begin_phase(commit ? "reopen acknowledged commit" : "reopen acknowledged rollback");
    ok = EXPECT_STATUS(NtOpenTransactionManager(&tm, GENERIC_ALL, nullptr, path, nullptr, 0), STATUS_SUCCESS) &&
         EXPECT_STATUS(NtOpenResourceManager(&rm, GENERIC_ALL, tm, &rm_id, nullptr), STATUS_SUCCESS) &&
         EXPECT_SUCCESS(NtRecoverResourceManager(rm)) && receive(rm, 0x2000, nullptr, nullptr, nullptr);
done:
    ok = close_handle(&en, "close enlistment") && ok;
    ok = close_handle(&tx, "close transaction") && ok;
    ok = close_handle(&rm, "close resource manager") && ok;
    ok = close_handle(&tm, "close manager") && ok;
    return ok;
}

static BOOL seek(HANDLE file, DWORD offset)
{
    DWORD position = SetFilePointer(file, (LONG)offset, nullptr, FILE_BEGIN);
    return check_win32("SetFilePointer", position != INVALID_SET_FILE_POINTER) &&
           check_value("file position", position, offset);
}

static BOOL read_exact(HANDLE file, PVOID buffer, DWORD size)
{
    DWORD read;
    return check_win32("ReadFile", ReadFile(file, buffer, size, &read, nullptr)) &&
           check_value("bytes read", read, size);
}

static BOOL write_and_flush(HANDLE file, const void *buffer, DWORD size)
{
    DWORD written;
    return check_win32("WriteFile", WriteFile(file, buffer, size, &written, nullptr)) &&
           check_value("bytes written", written, size) &&
           check_win32("FlushFileBuffers", FlushFileBuffers(file));
}

/* The fixture creates a single container. Read the newest base slot so
 * the short write lands just beyond the committed prefix. */
static const UCHAR torn_tail[] = {'M', 'F', 'L', 'K', 0, 0};

static BOOL write_torn_tail(const WCHAR *base, HANDLE container, DWORD *offset)
{
    enum { SlotSize = 0x40000, CheckpointField = 72 };
    HANDLE file = CreateFileW(base, GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (!check_win32("CreateFileW(base)", file != INVALID_HANDLE_VALUE))
        return FALSE;
    UCHAR slot[2][88];
    BOOL ok = read_exact(file, slot[0], sizeof(slot[0])) && seek(file, SlotSize) &&
              read_exact(file, slot[1], sizeof(slot[1]));
    ok = check_win32("CloseHandle(base)", CloseHandle(file)) && ok;
    if (!ok)
        return FALSE;
    ULONGLONG first, second, tail;
    memcpy(&first, slot[0] + 16, sizeof(first));
    memcpy(&second, slot[1] + 16, sizeof(second));
    memcpy(&tail, slot[second > first] + CheckpointField, sizeof(tail));
    if (tail < 512 || tail >= 0x7ff000 || (tail & 511)) {
        char message[128];
        _snprintf(message, sizeof(message), "FAIL %s: invalid container checkpoint 0x%llx\r\n", phase, tail);
        output(message);
        return FALSE;
    }
    *offset = (DWORD)tail;
    return seek(container, *offset) && write_and_flush(container, torn_tail, sizeof(torn_tail));
}

static BOOL check_cleared_tail(HANDLE file, DWORD offset)
{
    UCHAR data[sizeof(torn_tail)], zero[sizeof(torn_tail)] = {};
    if (!seek(file, offset) || !read_exact(file, data, sizeof(data)))
        return FALSE;
    if (!memcmp(data, zero, sizeof(data)))
        return TRUE;
    char message[160];
    _snprintf(message, sizeof(message), "FAIL %s: container offset 0x%08lx contains %02x %02x %02x %02x %02x %02x\r\n",
              phase, offset, (unsigned)data[0], (unsigned)data[1], (unsigned)data[2], (unsigned)data[3],
              (unsigned)data[4], (unsigned)data[5]);
    output(message);
    return FALSE;
}

static BOOL check_storage(PUNICODE_STRING path, const WCHAR *base, const WCHAR *container)
{
    begin_phase("inject torn tail");
    HANDLE f = CreateFileW(container, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (!check_win32("CreateFileW(container)", f != INVALID_HANDLE_VALUE))
        return FALSE;
    DWORD tail_offset;
    BOOL ok = write_torn_tail(base, f, &tail_offset);
    if (!check_win32("CloseHandle(container)", CloseHandle(f)) || !ok)
        return FALSE;

    begin_phase("reopen after torn tail");
    HANDLE tm = nullptr;
    ok = EXPECT_STATUS(NtOpenTransactionManager(&tm, GENERIC_ALL, nullptr, path, nullptr, 0), STATUS_SUCCESS);
    if (!close_handle(&tm, "close manager after torn-tail reopen") || !ok)
        return FALSE;

    begin_phase("verify cleared torn tail");
    f = CreateFileW(container, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (!check_win32("CreateFileW(container)", f != INVALID_HANDLE_VALUE))
        return FALSE;
    if (!check_cleared_tail(f, tail_offset)) {
        check_win32("CloseHandle(container)", CloseHandle(f));
        return FALSE;
    }

    begin_phase("corrupt committed block");
    UCHAR byte;
    ok = seek(f, 516) && read_exact(f, &byte, 1);
    if (ok) {
        byte ^= 1;
        ok = seek(f, 516) && write_and_flush(f, &byte, 1);
    }
    if (!check_win32("CloseHandle(container)", CloseHandle(f)) || !ok)
        return FALSE;

    begin_phase("reject corrupt committed block");
    ok = EXPECT_STATUS(NtOpenTransactionManager(&tm, GENERIC_ALL, nullptr, path, nullptr, 0), (NTSTATUS)0xc01a000a) &&
         check_value("manager handle after failure", (ULONG_PTR)tm, 0);
    return close_handle(&tm, "close manager after corrupt-block open") && ok;
}

static BOOL is_container_name(const WCHAR *name, SIZE_T base_chars)
{
    /* DOS wildcard matching also returns the bare .blf for a .blf.* search.
     * KTM's CLFS container names end in a dot and eight hexadecimal digits. */
    if (wcslen(name) != base_chars + 9 || name[base_chars] != L'.')
        return FALSE;
    for (SIZE_T i = base_chars + 1; i < base_chars + 9; ++i) {
        WCHAR ch = name[i];
        if (!(ch >= L'0' && ch <= L'9') && !(ch >= L'a' && ch <= L'f'))
            return FALSE;
    }
    return TRUE;
}

void mainCRTStartup(void)
{
    WCHAR temp[MAX_PATH], unique[MAX_PATH], base[MAX_PATH], pattern[MAX_PATH], container[MAX_PATH];
    begin_phase("create scratch path");
    DWORD chars = GetTempPathW(MAX_PATH, temp);
    if (!check_win32("GetTempPathW", chars != 0))
        goto failed;
    if (chars > MAX_PATH - 50) {
        output("FAIL create scratch path: temporary directory is too long for journal filenames\r\n");
        goto failed;
    }
    if (!check_win32("GetTempFileNameW", GetTempFileNameW(temp, L"ktm", 0, unique) != 0))
        goto failed;
    UNICODE_STRING path = {(USHORT)(lstrlenW(unique) * sizeof(WCHAR)), (USHORT)(lstrlenW(unique) * sizeof(WCHAR)), unique};
    BOOL ok = decision(&path, TRUE) && decision(&path, FALSE);
    lstrcpyW(base, unique);
    lstrcatW(base, L".blf");
    SIZE_T base_chars = wcslen(base) - chars;
    lstrcpyW(pattern, base);
    lstrcatW(pattern, L".*");
    begin_phase("locate journal container");
    WIN32_FIND_DATAW entry;
    HANDLE find = FindFirstFileW(pattern, &entry);
    if (find != INVALID_HANDLE_VALUE) {
        ULONG containers = 0;
        do {
            if (!is_container_name(entry.cFileName, base_chars))
                continue;
            if (++containers == 1) {
                lstrcpyW(container, temp);
                lstrcatW(container, entry.cFileName);
            }
        } while (FindNextFileW(find, &entry));
        ok = check_win32("FindNextFileW", GetLastError() == ERROR_NO_MORE_FILES) && ok;
        ok = check_win32("FindClose", FindClose(find)) && ok;
        if (ok)
            ok = check_value("container count", containers, 1);
        if (containers == 1) {
            if (ok)
                ok = check_storage(&path, base, container);
            DeleteFileW(container);
        }
    } else if (ok) {
        ok = check_win32("FindFirstFileW", FALSE);
    }
    DeleteFileW(base);
    DeleteFileW(unique);
    if (ok) {
        output("REGRESSION PASS batch26b-journal\r\n");
        ExitProcess(0);
    }
failed:
    output("FAIL batch26b-journal\r\n");
    ExitProcess(1);
}
