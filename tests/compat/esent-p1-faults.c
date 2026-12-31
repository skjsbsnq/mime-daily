/* Compile a private copy of the engine into this PE. Interpose only on
 * snapshot.c, leaving the installed ABI and the tested DLL untouched. */
#include "../../guest/esent/ese.h"
#define ESENT_FAULT_TEST
static void fault_tests(void);
static void crash_child(void);
#include "esent-p1.c"

BOOL WINAPI DllMain(HINSTANCE, DWORD, void *);
enum { NONE, DENIED, COLLISION, SHORT_WRITE, FULL, FLUSH, CLOSE, RENAME, FAIL_UNDO, INTERRUPT, CLEANUP_EXIT };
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
    BOOL ok = SetFileInformationByHandle(h, kind, data, size);
    if (ok && ((fault == INTERRUPT && kind == FileRenameInfo) ||
               (fault == CLEANUP_EXIT && kind == FileDispositionInfo)) && ++calls == fail_at)
        ExitProcess(77);
    return ok;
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

static BOOL open_store(STORE *store, LPCWSTR path)
{
    JET_COLUMNDEF def = {.cbStruct = sizeof(def)};
    if (JetAttachDatabaseW(ses, path, 0) || JetOpenDatabaseW(ses, path, 0, &store->db, 0) ||
        JetOpenTableW(ses, store->db, L"items", 0, 0, 0, &store->table) ||
        JetGetTableColumnInfoW(ses, store->table, L"value", &def, sizeof(def), JET_ColInfo))
        return FALSE;
    store->col = def.columnid;
    return TRUE;
}

/* These are separate guest processes. No normal JetTerm or error cleanup
 * runs between publication and the next process's attach. */
static void crash_child(void)
{
    LPCWSTR cmd = GetCommandLineW();
    BOOL shared = !lstrcmpW(cmd, L"crash-shared");
    if (!shared && lstrcmpW(cmd, L"crash-prepare") && lstrcmpW(cmd, L"crash-before") &&
        lstrcmpW(cmd, L"crash-after") && lstrcmpW(cmd, L"crash-cleanup"))
        return;
    DllMain(0, DLL_PROCESS_ATTACH, 0);
    start(4096);
    STORE a, b;
    BOOL ready = shared ? open_store(&a, L"first.edb") && open_store(&b, L"other\\last.edb")
                        : create(ses, &a, L"first.edb", 1) && create(ses, &b, L"other\\last.edb", 9);
    check(ready && !JetBeginTransaction(ses) && insert(ses, &a, 2) && insert(ses, &b, 10), "prepare cross-directory commit");
    /* Two directory journals, then the two databases. */
    if (!lstrcmpW(cmd, L"crash-cleanup"))
        inject(CLEANUP_EXIT, 2); /* Delete the undo copy, then one of the journals. */
    else
        inject(INTERRUPT, !lstrcmpW(cmd, L"crash-prepare") ? 1 : (shared || !lstrcmpW(cmd, L"crash-before")) ? 3 : 4);
    JetCommitTransaction(ses, fail_at == 3 ? JET_bitCommitLazyFlush : 0);
    ExitProcess(78);
}

static void recovery_tests(void)
{
    WCHAR exe[MAX_PATH], dir[MAX_PATH];
    check(CreateDirectoryW(L"other", 0) && GetModuleFileNameW(nullptr, exe, MAX_PATH) &&
          GetCurrentDirectoryW(MAX_PATH, dir), "recovery fixture");
    enum { BEFORE, AFTER, CLEANUP, PREPARE, SHARED, MODE_COUNT };
    LPCWSTR modes[MODE_COUNT] = {L"crash-before", L"crash-after", L"crash-cleanup", L"crash-prepare", L"crash-shared"};
    LPCWSTR last = L"other\\last.edb";
    for (int i = 0; i < MODE_COUNT; i++) {
        STORE held;
        if (i == SHARED) {
            STORE second;
            start(4096);
            check(create(ses, &held, L"first.edb", 1) && create(ses, &second, last, 9) &&
                  !JetCloseDatabase(ses, second.db, 0) && !JetDetachDatabaseW(ses, last),
                  "keep first database attached across child commit");
        }
        WCHAR cmd[32];
        lstrcpyW(cmd, modes[i]);
        STARTUPINFOW si = {.cb = sizeof(si)};
        PROCESS_INFORMATION pi = {};
        DWORD code;
        check(CreateProcessW(exe, cmd, nullptr, nullptr, FALSE, 0, nullptr, dir, &si, &pi) &&
              WaitForSingleObject(pi.hProcess, 20000) == WAIT_OBJECT_0 &&
              GetExitCodeProcess(pi.hProcess, &code) && code == 77, "writer stopped at publication boundary");
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (i != SHARED)
            start(4096);
        ULONG rows = i == BEFORE || i == PREPARE ? 1 : 2;
        if (i == SHARED) {
            check(exists(L"~mime-tx.v1") && insert(ses, &held, 2) && !exists(L"~mime-tx.v1") &&
                  !JetCloseDatabase(ses, held.db, 0) && !JetDetachDatabaseW(ses, L"first.edb") &&
                  verify(last, 9, 1) && verify(L"first.edb", 1, 2),
                  "existing connection recovers interrupted set before publishing a single write");
        } else if (i == CLEANUP || i == PREPARE) {
            /* A directory whose journal has not appeared yet or has already
             * been removed can legitimately receive a later, independent write. */
            STORE next;
            check(exists(L"~mime-tx.v1") && !exists(L"other\\~mime-tx.v1") && open_store(&next, last),
                  "open member outside remaining journal directory");
            check(insert(ses, &next, 9 + rows) && !JetCloseDatabase(ses, next.db, 0) &&
                  !JetDetachDatabaseW(ses, last), "commit later independent row");
            check(verify(L"first.edb", 1, rows) && verify(last, 9, rows + 1),
                  i == CLEANUP ? "interrupted cleanup preserves later writes" : "partial preparation preserves later writes");
        } else {
            check(verify(last, 9, rows) && verify(L"first.edb", 1, rows),
                  i == AFTER ? "completed set survives interrupted cleanup" : "last member reverses interrupted set");
        }
        check(!JetTerm(inst), "close recovery fixture");
        check(DeleteFileW(L"first.edb") && DeleteFileW(L"other\\last.edb"), "clear recovered set");
    }
    check(RemoveDirectoryW(L"other"), "no recovery debris");
}

static void fault_tests(void)
{
    DllMain(0, DLL_PROCESS_ATTACH, 0);
    recovery_tests();
    start(4096);
    STORE a, b;
    check(!JetBeginSessionW(inst, &reader, 0, 0), "independent remount session");
    inject(COLLISION, 1);
    check(create(ses, &a, L"x", 17) && calls > 1 && marker(collision, FALSE) && DeleteFileW(collision),
          "CREATE_NEW retries without clobbering a collision");
    inject(NONE, 0);
    check(!JetPrepareUpdate(ses, a.table, JET_prepInsert), "prepare implicit insert");
    ULONG value = 18;
    check(!JetSetColumn(ses, a.table, a.col, &value, sizeof(value), 0, 0), "set implicit insert");
    inject(FULL, 1);
    check(JetUpdate(ses, a.table, 0, 0, 0) == JET_errDiskFull &&
          JetCommitTransaction(ses, 0) == JET_errNotInTransaction, "failed implicit update reports error and unwinds");
    inject(FLUSH, 1);
    check(!JetMove(ses, a.table, (LONG)JET_MoveFirst, 0) && JetDelete(ses, a.table) == JET_errDiskIO &&
          JetCommitTransaction(ses, 0) == JET_errNotInTransaction, "failed implicit delete reports error and unwinds");
    inject(NONE, 0);
    check(!JetMove(ses, a.table, (LONG)JET_MoveFirst, 0) &&
          JetMove(ses, a.table, JET_MoveNext, 0) == JET_errNoCurrentRecord && on_disk(L"x", 17, 1),
          "failed implicit writes leave one original row");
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
    inject(RENAME, 1);
    check(JetCommitTransaction(ses, 0) == JET_errDiskIO && calls == 1 && !exists(L"~mime-tx.v1"),
          "journal publication fails before either target moves");
    inject(RENAME, 3);
    check(JetCommitTransaction(ses, 0) == JET_errDiskIO && calls == 4, "second database rename fails, first reversed");
    inject(NONE, 0);
    check(on_disk(L"x", 17, 7) && on_disk(L"y.edb", 31, 1), "both originals remount after rollback");
    check(marker(L"~mime-tx.v1", TRUE), "occupy preferred journal name");
    inject(FAIL_UNDO, 3);
    check(JetCommitTransaction(ses, 0) == JET_errRollbackError && calls == 4 && exists(L"~mime-tx.b1"),
          "failed rollback keeps the alternate journal");
    inject(NONE, 0);
    check(!JetCommitTransaction(ses, 0) && marker(L"~mime-tx.v1", FALSE) &&
          DeleteFileW(L"~mime-tx.v1") && !exists(L"~mime-tx.b1") &&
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
