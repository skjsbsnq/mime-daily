/* ESENT on-disk contracts. All files live in a fresh private directory. */
#include "../../guest/esent/jet.h"

#ifdef ESENT_FAULT_TEST
#define API(name, args) JET_ERR WINAPI name args
#else
#define API(name, args) __declspec(dllimport) JET_ERR WINAPI name args
#endif
API(JetSetSystemParameterW, (JET_INSTANCE *, JET_SESID, ULONG, JET_API_PTR, LPCWSTR));
API(JetCreateInstanceW, (JET_INSTANCE *, LPCWSTR));
API(JetInit, (JET_INSTANCE *));
API(JetBeginSessionW, (JET_INSTANCE, JET_SESID *, LPCWSTR, LPCWSTR));
API(JetTerm, (JET_INSTANCE));
API(JetCreateDatabaseW, (JET_SESID, LPCWSTR, LPCWSTR, JET_DBID *, JET_GRBIT));
API(JetAttachDatabaseW, (JET_SESID, LPCWSTR, JET_GRBIT));
API(JetOpenDatabaseW, (JET_SESID, LPCWSTR, LPCWSTR, JET_DBID *, JET_GRBIT));
API(JetCloseDatabase, (JET_SESID, JET_DBID, JET_GRBIT));
API(JetDetachDatabaseW, (JET_SESID, LPCWSTR));
API(JetGetDatabaseFileInfoW, (LPCWSTR, void *, ULONG, ULONG));
API(JetCreateTableW, (JET_SESID, JET_DBID, LPCWSTR, ULONG, ULONG, JET_TABLEID *));
API(JetOpenTableW, (JET_SESID, JET_DBID, LPCWSTR, const void *, ULONG, JET_GRBIT, JET_TABLEID *));
API(JetAddColumnW, (JET_SESID, JET_TABLEID, LPCWSTR, const JET_COLUMNDEF *, const void *, ULONG, JET_COLUMNID *));
API(JetGetTableColumnInfoW, (JET_SESID, JET_TABLEID, LPCWSTR, void *, ULONG, ULONG));
API(JetBeginTransaction, (JET_SESID));
API(JetRollback, (JET_SESID, JET_GRBIT));
API(JetDelete, (JET_SESID, JET_TABLEID));
API(JetCloseTable, (JET_SESID, JET_TABLEID));
API(JetRenameColumnW, (JET_SESID, JET_TABLEID, LPCWSTR, LPCWSTR, JET_GRBIT));
API(JetCreateIndexW, (JET_SESID, JET_TABLEID, LPCWSTR, JET_GRBIT, LPCWSTR, ULONG, ULONG));
API(JetDeleteIndexW, (JET_SESID, JET_TABLEID, LPCWSTR));
API(JetSetCurrentIndexW, (JET_SESID, JET_TABLEID, LPCWSTR));
API(JetDeleteTableW, (JET_SESID, JET_DBID, LPCWSTR));
API(JetCompactW, (JET_SESID, LPCWSTR, LPCWSTR, void *, void *, JET_GRBIT));
API(JetGetAttachInfoW, (WCHAR *, ULONG, ULONG *));
API(JetGetAttachInfoA, (char *, ULONG, ULONG *));
API(JetCommitTransaction, (JET_SESID, JET_GRBIT));
API(JetPrepareUpdate, (JET_SESID, JET_TABLEID, ULONG));
API(JetSetColumn, (JET_SESID, JET_TABLEID, JET_COLUMNID, const void *, ULONG, JET_GRBIT, JET_SETINFO *));
API(JetUpdate, (JET_SESID, JET_TABLEID, void *, ULONG, ULONG *));
API(JetMove, (JET_SESID, JET_TABLEID, LONG, JET_GRBIT));
API(JetRetrieveColumn, (JET_SESID, JET_TABLEID, JET_COLUMNID, void *, ULONG, ULONG *, JET_GRBIT, void *));
API(JetBeginExternalBackup, (JET_GRBIT));
API(JetOpenFileW, (LPCWSTR, JET_HANDLE *, ULONG *, ULONG *));
API(JetCloseFile, (JET_HANDLE));
API(JetEndExternalBackup, (void));
API(JetBackupA, (LPCSTR, JET_GRBIT, void *));
API(JetBackupW, (LPCWSTR, JET_GRBIT, void *));
API(JetBackupInstanceA, (JET_INSTANCE, LPCSTR, JET_GRBIT, void *));
API(JetBackupInstanceW, (JET_INSTANCE, LPCWSTR, JET_GRBIT, void *));
API(JetRestoreW, (LPCWSTR, void *));
API(JetRestoreA, (LPCSTR, void *));
API(JetRestore2W, (LPCWSTR, LPCWSTR, void *));
API(JetRestore2A, (LPCSTR, LPCSTR, void *));
API(JetRestoreInstanceW, (JET_INSTANCE, LPCWSTR, LPCWSTR, void *));
API(JetRestoreInstanceA, (JET_INSTANCE, LPCSTR, LPCSTR, void *));

static void check(BOOL ok, const char *name)
{
    DWORD n;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &n, 0);
    WriteFile(out, name, lstrlenA(name), &n, 0);
    WriteFile(out, "\r\n", 2, &n, 0);
    if (!ok)
        ExitProcess(1);
}

static BOOL exists(LPCWSTR path)
{
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

static BOOL marker(LPCWSTR path, BOOL create)
{
    HANDLE h = CreateFileW(path, create ? GENERIC_WRITE : GENERIC_READ, 0, 0, create ? CREATE_NEW : OPEN_EXISTING, 0, 0);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD got, word = 0x12345678;
    BOOL ok = create ? WriteFile(h, &word, 4, &got, 0) : ReadFile(h, &word, 4, &got, 0);
    return CloseHandle(h) && ok && got == 4 && word == 0x12345678;
}

static BOOL change_word(LPCWSTR path, DWORD offset, DWORD value)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD got;
    BOOL ok = SetFilePointer(h, offset, 0, FILE_BEGIN) == offset && WriteFile(h, &value, 4, &got, 0) && got == 4;
    return CloseHandle(h) && ok;
}

static JET_INSTANCE inst;
static JET_SESID ses;

static void start(ULONG page)
{
    inst = 0;
    check(!JetSetSystemParameterW(0, 0, JET_paramDatabasePageSize, page, 0) &&
          !JetInit(&inst) && !JetBeginSessionW(inst, &ses, 0, 0), "set page size and start");
}

typedef struct {
    JET_DBID db;
    JET_TABLEID table;
    JET_COLUMNID col;
} STORE;

static BOOL insert(JET_SESID s, STORE *db, ULONG value)
{
    return !JetPrepareUpdate(s, db->table, JET_prepInsert) &&
           !JetSetColumn(s, db->table, db->col, &value, sizeof(value), 0, 0) && !JetUpdate(s, db->table, 0, 0, 0);
}

static BOOL create(JET_SESID s, STORE *db, LPCWSTR path, ULONG value)
{
    JET_COLUMNDEF def = {.cbStruct = sizeof(def), .coltyp = JET_coltypLong};
    return !JetCreateDatabaseW(s, path, 0, &db->db, 0) &&
           !JetCreateTableW(s, db->db, L"items", 1, 100, &db->table) &&
           !JetAddColumnW(s, db->table, L"value", &def, 0, 0, &db->col) &&
           !JetBeginTransaction(s) && insert(s, db, value) && !JetCommitTransaction(s, 0);
}

static BOOL read_rows(JET_SESID ses, LPCWSTR path, ULONG first, ULONG rows)
{
    JET_DBID db;
    JET_TABLEID table;
    JET_COLUMNDEF def = {.cbStruct = sizeof(def)};
    if (JetAttachDatabaseW(ses, path, JET_bitDbReadOnly) || JetOpenDatabaseW(ses, path, 0, &db, 0) ||
        JetOpenTableW(ses, db, L"items", 0, 0, 0, &table) ||
        JetGetTableColumnInfoW(ses, table, L"value", &def, sizeof(def), JET_ColInfo) ||
        JetBeginTransaction(ses))
        return FALSE;
    for (ULONG i = 0; i < rows; i++) {
        ULONG got = 0, value = 0;
        if (JetMove(ses, table, i ? JET_MoveNext : (LONG)JET_MoveFirst, 0) ||
            JetRetrieveColumn(ses, table, def.columnid, &value, sizeof(value), &got, 0, 0) ||
            got != sizeof(value) || value != first + i)
            return FALSE;
    }
    return JetMove(ses, table, JET_MoveNext, 0) == JET_errNoCurrentRecord &&
           !JetRollback(ses, 0) && !JetCloseDatabase(ses, db, 0) && !JetDetachDatabaseW(ses, path);
}

static BOOL verify(LPCWSTR path, ULONG first, ULONG rows)
{
    return read_rows(ses, path, first, rows);
}

#ifndef ESENT_FAULT_TEST
static void snapshot_tests(void)
{
    STORE a;
    start(4096);
    check(create(ses, &a, L"source.edb", 50) && !JetBeginTransaction(ses) && insert(ses, &a, 51) &&
          !JetCommitTransaction(ses, JET_bitCommitLazyFlush), "lazy commit before compact");
    check(!JetCompactW(ses, L".\\source.edb", L"compact.edb", 0, 0, 0) &&
          verify(L"compact.edb", 50, 2), "relative compact includes lazy commit");
    static const WCHAR key[] = L"+value\0";
    check(!JetCreateIndexW(ses, a.table, L"stored", 0, key, sizeof(key), 100) &&
          !JetBeginTransaction(ses) && !JetDeleteIndexW(ses, a.table, L"stored") &&
          !JetCreateIndexW(ses, a.table, L"pending", 0, key, sizeof(key), 100) &&
          !JetRenameColumnW(ses, a.table, L"value", L"renamed", 0), "pending column and index changes");
    check(!JetCloseTable(ses, a.table) && !JetDeleteTableW(ses, a.db, L"items") && CreateDirectoryW(L"pending", 0) &&
          !JetBackupW(L"pending", 0, 0), "take backup while table deletion pending");
    check(!JetRollback(ses, 0) && !JetTerm(inst) && !JetRestore2W(L"pending", L"restored", 0),
          "rollback delete and restore");
    start(4096);
    check(verify(L"restored\\source.edb", 50, 2) && verify(L"source.edb", 50, 2),
          "first transaction sees committed schema and records");
    LPCWSTR restored = L"restored\\source.edb";
    check(!JetAttachDatabaseW(ses, restored, JET_bitDbReadOnly) && !JetOpenDatabaseW(ses, restored, 0, &a.db, 0) &&
          !JetOpenTableW(ses, a.db, L"items", 0, 0, 0, &a.table) &&
          !JetSetCurrentIndexW(ses, a.table, L"stored") && !JetMove(ses, a.table, (LONG)JET_MoveFirst, 0) &&
          JetSetCurrentIndexW(ses, a.table, L"pending") == JET_errIndexNotFound,
          "only committed indexes restored");
    check(!JetTerm(inst), "end snapshot tests");
}

static void inventory_tests(void)
{
    start(4096);
    WCHAR leaf[195];
    for (int i = 0; i < 194; i++)
        leaf[i] = L'b';
    leaf[194] = 0;
    for (int i = 0; i < 22; i++) {
        leaf[0] = L'a' + i;
        check(CopyFileW(L"compact.edb", leaf, TRUE) && !JetAttachDatabaseW(ses, leaf, JET_bitDbReadOnly),
              "attach long path");
    }
    static WCHAR wide[22 * MAX_PATH + 1];
    static char ansi[22 * MAX_PATH * 4 + 1];
    ULONG w, a, got;
    check(!JetBeginExternalBackup(0) && !JetGetAttachInfoW(0, 0, &w) && !JetGetAttachInfoA(0, 0, &a) &&
          w > 4096 * sizeof(WCHAR) && a > 4096 && w <= sizeof(wide) && a <= sizeof(ansi),
          "measure full attach list in bytes");
    check(JetGetAttachInfoW(wide, w - 2, &got) == JET_errBufferTooSmall && got == w &&
          JetGetAttachInfoA(ansi, a - 1, &got) == JET_errBufferTooSmall && got == a,
          "no silent partial attach list");
    check(!JetGetAttachInfoW(wide, w, &got) && got == w && !JetGetAttachInfoA(ansi, a, &got) && got == a,
          "read full W and A inventories");
    WCHAR *wp = wide;
    char *ap = ansi;
    for (int i = 0; i < 22; i++) {
        check(*wp && *ap, "inventory member");
        wp += lstrlenW(wp) + 1;
        ap += lstrlenA(ap) + 1;
    }
    check(!*wp && !*ap && (wp - wide + 1) * sizeof(WCHAR) == w && ap - ansi + 1 == a &&
          !JetEndExternalBackup() && !JetTerm(inst), "exact double termination");
}

static void page_tests(void)
{
    ULONG pages[] = {2048, 4096, 8192, 16384, 32768};
    ULONG invalid[] = {0, 1024, 2049, 6144, 65536};
    STORE db;
    ULONG ps;
    for (ULONG i = 0; i < 5; i++) {
        check(JetSetSystemParameterW(0, 0, JET_paramDatabasePageSize, invalid[i], 0) == JET_errInvalidParameter,
              "reject invalid page size");
        start(pages[i]);
        check(create(ses, &db, L"pages", pages[i]) && !JetBeginTransaction(ses) &&
              insert(ses, &db, pages[i] + 1) && !JetCommitTransaction(ses, 0) &&
              !JetCloseDatabase(ses, db.db, 0) && !JetDetachDatabaseW(ses, L"pages"), "commit two rows and detach");
        check(!JetGetDatabaseFileInfoW(L"pages", &ps, sizeof(ps), JET_DbInfoPageSize) && ps == pages[i] &&
              verify(L"pages", pages[i], 2), "read exact page size and remount both values");
        if (!i) {
            check(CopyFileW(L"pages", L"bad", TRUE) && change_word(L"bad", 4104, 0) &&
                  JetGetDatabaseFileInfoW(L"bad", &ps, 4, JET_DbInfoPageSize) == JET_errDatabaseCorrupted &&
                  JetAttachDatabaseW(ses, L"bad", 0) == JET_errDatabaseCorrupted && DeleteFileW(L"bad"),
                  "2K requires Mime signature, no real parser fallback");
        }
        check(change_word(L"pages", 0, 0) &&
              JetGetDatabaseFileInfoW(L"pages", &ps, 4, JET_DbInfoPageSize) == JET_errDatabaseCorrupted &&
              JetAttachDatabaseW(ses, L"pages", 0) == JET_errDatabaseCorrupted, "reject corrupt checksum");
        check(!JetTerm(inst) && DeleteFileW(L"pages"), "close page fixture");
    }
}

static void backup_tests(void)
{
    STORE a, b;
    start(2048);
    check(CreateDirectoryW(L"bak", 0) && CreateDirectoryW(L"old", 0) && CreateDirectoryW(L"one", 0),
          "backup directories");
    check(create(ses, &a, L"one.dat", 71) && !JetBackupA("one", 0, 0), "single non-edb backup A");
    check(create(ses, &b, L"two.edb", 82) && !JetBackupW(L"bak", 0, 0), "mixed backup W");
    JET_HANDLE backup_file;
    ULONG low, high;
    check(!JetBeginExternalBackup(0) && !JetOpenFileW(L".\\one.dat", &backup_file, &low, &high) && low && !high &&
          !JetCloseFile(backup_file) && !JetEndExternalBackup(), "external backup still opens a relative database path");
    check(JetRestoreA("bak", 0) == JET_errAlreadyInitialized &&
          JetRestoreInstanceW(inst, L"bak", 0, 0) == JET_errAlreadyInitialized, "initialized restore rejected");
    check(!JetTerm(inst) && DeleteFileW(L"one.dat") && DeleteFileW(L"two.edb"), "remove originals");
    check(JetRestoreW(L"old", 0) == JET_errInvalidBackup && JetRestore2A("old", "out", 0) < 0, "empty backup fails");
    check(!JetRestoreA("one", 0), "original single A");
    start(8192);
    check(verify(L"one.dat", 71, 1) && !JetTerm(inst), "read single original");
    check(!JetRestoreW(L"bak", 0) && marker(L"bak\\unrelated.edb", TRUE) && !JetRestore2A("bak", "out", 0) &&
          !exists(L"out\\unrelated.edb"), "original W and explicit A ignore unrelated files");
    start(8192);
    check(verify(L"one.dat", 71, 1) && verify(L"two.edb", 82, 1) &&
          verify(L"out\\one.dat", 71, 1) && verify(L"out\\two.edb", 82, 1) && !JetTerm(inst), "all four restored values");
    check(CopyFileW(L"one.dat", L"old\\one.dat", TRUE) && CopyFileW(L"two.edb", L"old\\two.edb", TRUE) &&
          marker(L"old\\notes", TRUE) && JetRestoreA("old", 0) == JET_errInvalidBackup &&
          !JetRestore2W(L"old", L"legacy", 0) && !exists(L"legacy\\notes"), "explicit legacy backup only");
    start(4096);
    check(verify(L"legacy\\one.dat", 71, 1) && verify(L"legacy\\two.edb", 82, 1) && !JetTerm(inst),
          "legacy mixed content");
    check(DeleteFileW(L"out\\two.edb") && DeleteFileW(L"out\\one.dat"), "replace destination fixture");
    start(4096);
    check(create(ses, &b, L"out\\two.edb", 900) && !JetTerm(inst), "different destination data");
    check(CreateDirectoryW(L"out\\one.dat", 0) && JetRestore2W(L"bak", L"out", 0) == JET_errFileAccessDenied &&
          RemoveDirectoryW(L"out\\one.dat"), "directory conflict");
    check(marker(L"out\\one.dat", TRUE) && JetRestore2A("bak", "out", 0) < 0 &&
          marker(L"out\\one.dat", FALSE) && DeleteFileW(L"out\\one.dat"), "unrelated target protected");
    check(MoveFileW(L"bak\\one.dat", L"saved") && JetRestore2W(L"bak", L"out", 0) == JET_errFileNotFound &&
          !exists(L"out\\one.dat"), "missing second source fails");
    check(CopyFileW(L"saved", L"bak\\one.dat", TRUE) && change_word(L"bak\\one.dat", 5000, 7) &&
          JetRestore2W(L"bak", L"out", 0) == JET_errDatabaseCorrupted &&
          DeleteFileW(L"bak\\one.dat") && MoveFileW(L"saved", L"bak\\one.dat"), "CRC detects changed payload");
    start(4096);
    check(verify(L"out\\two.edb", 900, 1) && !JetTerm(inst), "first destination unchanged after failures");
    check(!JetCreateInstanceW(&inst, L"restore") && !JetRestoreInstanceA(inst, "bak", "out", 0) &&
          !JetRestoreInstanceW(inst, L"bak", L"", 0) && !JetInit(&inst) && !JetBeginSessionW(inst, &ses, 0, 0),
          "instance A and W restore before init");
    check(verify(L"out\\two.edb", 82, 1) && verify(L"out\\one.dat", 71, 1) &&
          verify(L"two.edb", 82, 1) && verify(L"one.dat", 71, 1), "instance restored content");
    check(create(ses, &a, L"db-\u6570\u636e.db", 95) && CreateDirectoryW(L"ansi", 0) &&
          CreateDirectoryW(L"wide", 0) && !JetBackupInstanceA(inst, "ansi", 0, 0) &&
          !JetBackupInstanceW(inst, L"wide", 0, 0) && !JetTerm(inst), "instance backup A and W with Unicode database");
    check(DeleteFileW(L"db-\u6570\u636e.db") && !JetRestore2A("ansi", "", 0) &&
          !JetRestore2W(L"wide", L"unicode", 0), "empty destination means original path");
    start(8192);
    check(verify(L"db-\u6570\u636e.db", 95, 1) && verify(L"unicode\\db-\u6570\u636e.db", 95, 1) && !JetTerm(inst),
          "Unicode restored contents");
    check(change_word(L"bak\\mime-backup.v1", 20, 0) && JetRestoreW(L"bak", 0) == JET_errInvalidBackup &&
          JetRestore2W(L"bak", L"out", 0) == JET_errInvalidBackup, "corrupt inventory never falls back");
    check(marker(L"old\\mime-backup.v1", TRUE) && JetRestore2W(L"old", L"interrupted", 0) == JET_errInvalidBackup &&
          !exists(L"interrupted"), "incomplete backup marker prevents publication through legacy restore");
}

static DWORD WINAPI save_thread(void *arg)
{
    ULONG value = (ULONG)(ULONG_PTR)arg;
    JET_SESID s;
    STORE db;
    if (JetBeginSessionW(inst, &s, 0, 0) || !create(s, &db, value == 1 ? L"a" : L"a.tmp", value))
        return 1;
    for (ULONG i = 1; i < 16; i++)
        if (JetBeginTransaction(s) || !insert(s, &db, value + i) || JetCommitTransaction(s, 0))
            return 1;
    return 0;
}

static void save_tests(void)
{
    STORE a, b;
    start(4096);
    check(marker(L"sentinel.tmp", TRUE) && marker(L"sentinel.jtx", TRUE) && CreateDirectoryW(L"dir.tmp", 0) &&
          create(ses, &a, L"sentinel", 1) && create(ses, &b, L"dir", 51), "fixed tmp file and directory do not block");
    check(!JetBeginTransaction(ses) && insert(ses, &a, 2) && insert(ses, &b, 52) && !JetCommitTransaction(ses, 0) &&
          !JetTerm(inst) && marker(L"sentinel.tmp", FALSE) && marker(L"sentinel.jtx", FALSE) &&
          RemoveDirectoryW(L"dir.tmp"), "multi-db save preserves unrelated .tmp and .jtx");
    start(4096);
    check(verify(L"sentinel", 1, 2) && verify(L"dir", 51, 2), "multi-db remount");
    HANDLE threads[2];
    for (ULONG i = 0; i < 2; i++)
        threads[i] = CreateThread(0, 0, save_thread, (void *)(ULONG_PTR)(i + 1), 0, 0);
    for (ULONG i = 0; i < 2; i++) {
        DWORD code;
        check(threads[i] && WaitForSingleObject(threads[i], 20000) == WAIT_OBJECT_0 &&
              GetExitCodeThread(threads[i], &code) && !code && CloseHandle(threads[i]), "concurrent commit loop");
    }
    check(!JetTerm(inst), "close both databases");
    start(4096);
    check(verify(L"a", 1, 16) && verify(L"a.tmp", 2, 16), "databases named a and a.tmp retain all 32 rows");
    WCHAR path[MAX_PATH + 2];
    DWORD n = GetCurrentDirectoryW(MAX_PATH, path);
    path[n++] = L'\\';
    while (n < MAX_PATH - 1)
        path[n++] = L'x';
    path[n] = 0;
    check(create(ses, &a, path, 137) && !JetCloseDatabase(ses, a.db, 0) && !JetDetachDatabaseW(ses, path) &&
          verify(path, 137, 1) && DeleteFileW(path), "MAX_PATH minus one");
    path[n++] = L'y';
    path[n] = 0;
    check(JetCreateDatabaseW(ses, path, 0, &a.db, 0) == JET_errInvalidPath && !JetTerm(inst),
          "overlong path rejected without truncation");
}
#endif

static BOOL clean(LPCWSTR path)
{
    WIN32_FIND_DATAW data;
    HANDLE h = FindFirstFileW(L"*", &data);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    BOOL ok = TRUE;
    do {
        if (!lstrcmpW(data.cFileName, L".") || !lstrcmpW(data.cFileName, L".."))
            continue;
        if (data.cFileName[0] == L'~')
            ok = FALSE;
        else if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            ok = SetCurrentDirectoryW(data.cFileName) && clean(data.cFileName);
        else
            ok = DeleteFileW(data.cFileName);
    } while (ok && FindNextFileW(h, &data));
    FindClose(h);
    return ok && SetCurrentDirectoryW(L"..") && RemoveDirectoryW(path);
}

void mainCRTStartup(void)
{
#ifdef ESENT_FAULT_TEST
    crash_child();
#endif
    WCHAR temp[MAX_PATH];
    check(GetTempPathW(MAX_PATH, temp) && SetCurrentDirectoryW(temp) &&
          CreateDirectoryW(L"esent-p1", 0) && SetCurrentDirectoryW(L"esent-p1"), "fresh test directory");
#ifdef ESENT_FAULT_TEST
    fault_tests();
#else
    page_tests();
    backup_tests();
    save_tests();
    snapshot_tests();
    inventory_tests();
#endif
    check(clean(L"esent-p1"), "no staging or recovery files left");
    check(TRUE, "REGRESSION PASS");
    ExitProcess(0);
}
