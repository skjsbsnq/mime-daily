/* Compile a private copy of the engine into this PE. Interpose only on
 * snapshot.c, leaving the installed ABI and the tested DLL untouched. */
#include "../../guest/esent/ese.h"
#define ESENT_FAULT_TEST
static void fault_tests(void);
#include "esent-p1.c"

BOOL WINAPI DllMain(HINSTANCE, DWORD, void *);
enum { NONE, DENIED, COLLISION, SHORT_WRITE, FULL, FLUSH, CLOSE, RENAME, FAIL_UNDO };
static int fault, calls, fail_at;
static WCHAR collision[MAX_PATH];

static void inject(int kind, int at)
{
    fault = kind;
    calls = 0;
    fail_at = at;
}

static HANDLE test_create(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD mode,
                          DWORD attrs, HANDLE template)
{
    if (mode == CREATE_NEW && fault == DENIED) {
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    if (mode == CREATE_NEW && fault == COLLISION && ++calls == 1) {
        lstrcpyW(collision, path);
        check(marker(path, TRUE), "reserve first candidate with sentinel");
    }
    return CreateFileW(path, access, share, sa, mode, attrs, template);
}

static BOOL test_write(HANDLE h, const void *bytes, DWORD size, DWORD *written, OVERLAPPED *ov)
{
    if (fault == SHORT_WRITE && ++calls == fail_at)
        return WriteFile(h, bytes, size - 1, written, ov);
    if (fault == FULL && ++calls == fail_at) {
        SetLastError(ERROR_DISK_FULL);
        return FALSE;
    }
    return WriteFile(h, bytes, size, written, ov);
}

static BOOL test_flush(HANDLE h)
{
    if (fault == FLUSH && ++calls == fail_at) {
        SetLastError(ERROR_WRITE_FAULT);
        return FALSE;
    }
    return FlushFileBuffers(h);
}

static BOOL test_close(HANDLE h)
{
    BOOL ok = CloseHandle(h);
    if (fault == CLOSE && ++calls == fail_at)
        return FALSE;
    return ok;
}

static BOOL test_set(HANDLE h, FILE_INFO_BY_HANDLE_CLASS kind, void *data, DWORD size)
{
    if (kind == FileRenameInfo && (fault == RENAME || fault == FAIL_UNDO) &&
        (++calls == fail_at || (fault == FAIL_UNDO && calls > fail_at))) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return SetFileInformationByHandle(h, kind, data, size);
}

#define CreateFileW test_create
#define WriteFile test_write
#define FlushFileBuffers test_flush
#define CloseHandle test_close
#define SetFileInformationByHandle test_set
#include "../../guest/esent/snapshot.c"
#undef CreateFileW
#undef WriteFile
#undef FlushFileBuffers
#undef CloseHandle
#undef SetFileInformationByHandle

static JET_SESID reader;

static BOOL on_disk(LPCWSTR path, ULONG value, ULONG count)
{
    return CopyFileW(path, L"probe", TRUE) && read_rows(reader, L"probe", value, count) && DeleteFileW(L"probe");
}

static void fault_tests(void)
{
    DllMain(0, DLL_PROCESS_ATTACH, 0);
    start(4096);
    STORE a, b;
    check(!JetBeginSessionW(inst, &reader, 0, 0), "independent remount session");
    inject(COLLISION, 1);
    check(create(ses, &a, L"x", 17) && calls > 1 && marker(collision, FALSE) && DeleteFileW(collision),
          "CREATE_NEW retries without clobbering a collision");
    inject(NONE, 0);
    int faults[] = {DENIED, SHORT_WRITE, FULL, FLUSH, CLOSE, RENAME};
    JET_ERR errors[] = {JET_errFileAccessDenied, JET_errDiskIO, JET_errDiskFull,
                        JET_errDiskIO, JET_errFileClose, JET_errDiskIO};
    for (ULONG i = 0; i < 6; i++) {
        check(!JetBeginTransaction(ses) && insert(ses, &a, 18 + i), "begin retryable insert");
        inject(faults[i], 1);
        check(JetCommitTransaction(ses, 0) == errors[i], "exact injected commit error");
        inject(NONE, 0);
        check(on_disk(L"x", 17, i + 1), "remount intact original before retry");
        check(!JetCommitTransaction(ses, 0) && on_disk(L"x", 17, i + 2), "retry same transaction, verify every row");
    }
    check(create(ses, &b, L"y.edb", 31) && !JetBeginTransaction(ses) &&
          insert(ses, &a, 24) && insert(ses, &b, 32), "two-file commit");
    inject(RENAME, 2);
    check(JetCommitTransaction(ses, 0) == JET_errDiskIO && calls == 3, "second rename fails, first reversed");
    inject(NONE, 0);
    check(on_disk(L"x", 17, 7) && on_disk(L"y.edb", 31, 1) && !JetCommitTransaction(ses, 0) &&
          on_disk(L"x", 17, 8) && on_disk(L"y.edb", 31, 2), "verify rollback and multi-db retry");
    check(CreateDirectoryW(L"bak", 0), "empty backup folder");
    inject(FULL, 4);
    check(JetBackupA("bak", 0, 0) == JET_errDiskFull && RemoveDirectoryW(L"bak"), "failed backup removes partial copies");
    check(CreateDirectoryW(L"bak", 0), "retry empty backup folder");
    inject(RENAME, 6);
    check(JetBackupA("bak", 0, 0) == JET_errDiskIO && calls == 6 && RemoveDirectoryW(L"bak"),
          "failed manifest publication rolls back published backup files");
    inject(NONE, 0);
    check(CreateDirectoryW(L"bak", 0) && !JetBackupA("bak", 0, 0) && !JetTerm(inst) &&
          DeleteFileW(L"y.edb") && DeleteFileW(L"x"), "complete backup");
    start(4096);
    check(create(ses, &b, L"y.edb", 404) && !JetTerm(inst), "existing destination");
    inject(FULL, 3);
    check(JetRestoreA("bak", 0) == JET_errDiskFull && !exists(L"x"), "disk full staging second restore");
    inject(RENAME, 2);
    check(JetRestoreA("bak", 0) == JET_errDiskIO && calls == 3 && !exists(L"x"), "undo replaced first target");
    inject(NONE, 0);
    start(4096);
    check(verify(L"y.edb", 404, 1) && !JetTerm(inst), "remount prior destination data");
    inject(FAIL_UNDO, 2);
    check(JetRestoreA("bak", 0) == JET_errRollbackError && calls == 3, "report failed rollback");
    inject(NONE, 0);
    WIN32_FIND_DATAW find;
    HANDLE listing = FindFirstFileW(L"~*.jtx", &find);
    start(4096);
    check(listing != INVALID_HANDLE_VALUE && FindClose(listing) && verify(find.cFileName, 404, 1) &&
          DeleteFileW(find.cFileName) && !JetTerm(inst), "recovery file preserved and readable");
    check(DeleteFileW(L"y.edb"), "remove existing destination");
    inject(RENAME, 2);
    check(JetRestoreA("bak", 0) == JET_errDiskIO && !exists(L"x") && !exists(L"y.edb"), "undo newly created target");
    inject(NONE, 0);
    check(!JetRestoreA("bak", 0), "retry restore");
    start(4096);
    check(verify(L"x", 17, 8) && verify(L"y.edb", 31, 2) && !JetTerm(inst), "read all restored rows after retry");
    start(4096);
    inject(FLUSH, 1);
    check(JetCreateDatabaseW(ses, L"x", 0, &a.db, JET_bitDbOverwriteExisting) == JET_errDiskIO,
          "failed overwrite creation");
    inject(NONE, 0);
    check(verify(L"x", 17, 8) && !JetTerm(inst), "failed overwrite left original intact");
}
