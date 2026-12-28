#include <mime/win32/winbase.h>

#define RECORD_SIZE 350u
#define RECORD_COUNT 1500u
#define HAMMER_ROUNDS 40u
#define REG_ROUNDS 300u

static unsigned failures;
static volatile LONG g_stop_flusher;
static HANDLE g_seq_file = INVALID_HANDLE_VALUE;
static WCHAR g_temp_dir[MAX_PATH];

static void check(BOOL passed, PCSTR message)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, passed ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, message, lstrlenA(message), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !passed;
}

static void fill_record(BYTE *buf, DWORD seq)
{
    buf[0] = 'M';
    buf[1] = 'W';
    buf[2] = 'B';
    buf[3] = '1';
    buf[4] = (BYTE)(seq & 0xFF);
    buf[5] = (BYTE)((seq >> 8) & 0xFF);
    buf[6] = (BYTE)((seq >> 16) & 0xFF);
    buf[7] = (BYTE)((seq >> 24) & 0xFF);
    for (DWORD i = 8; i < RECORD_SIZE; i++)
        buf[i] = (BYTE)(((seq * 31u + i * 17u) % 251u) + 1u); /* never 0 */
}

static DWORD WINAPI flusher_proc(LPVOID arg)
{
    (void)arg;
    while (!InterlockedCompareExchange(&g_stop_flusher, 0, 0)) {
        FlushFileBuffers(g_seq_file);
        Sleep(0);
    }
    return 0;
}

static DWORD WINAPI wb_hammer_proc(LPVOID arg)
{
    WCHAR path[MAX_PATH];
    DWORD id = (DWORD)(ULONG_PTR)arg;
    BYTE block[RECORD_SIZE];
    fill_record(block, id + 0x10000u);
    if (!GetTempFileNameW(g_temp_dir, L"wbh", 0, path))
        return 0;
    for (;;) {
        HANDLE f = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            for (DWORD i = 0; i < 16; i++) {
                DWORD written = 0;
                WriteFile(f, block, sizeof(block), &written, nullptr);
            }
            FlushFileBuffers(f);
            CloseHandle(f);
        }
    }
}

static DWORD WINAPI reg_hammer_proc(LPVOID arg)
{
    DWORD id = (DWORD)(ULONG_PTR)arg;
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MimeTestFastMutexTerminate", 0, nullptr, 0,
                        KEY_READ | KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return 0;
    WCHAR name[32];
    name[0] = L'H';
    name[1] = (WCHAR)(L'0' + (id % 10));
    name[2] = 0;
    DWORD seq = id;
    for (;;) {
        seq++;
        RegSetValueExW(key, name, 0, REG_DWORD, (const BYTE *)&seq, sizeof(seq));
        if ((seq & 3u) == 0)
            RegFlushKey(key);
    }
}

static void cleanup_hammer_files(void)
{
    WCHAR pattern[MAX_PATH];
    WIN32_FIND_DATAW fd;
    lstrcpynW(pattern, g_temp_dir, MAX_PATH - 8);
    lstrcatW(pattern, L"wbh*.tmp");
    HANDLE find = FindFirstFileW(pattern, &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            WCHAR full[MAX_PATH];
            lstrcpynW(full, g_temp_dir, MAX_PATH);
            if (lstrlenW(full) + lstrlenW(fd.cFileName) + 1 < MAX_PATH) {
                lstrcatW(full, fd.cFileName);
                DeleteFileW(full);
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
}

static BOOL terminate_and_join(HANDLE thread, DWORD round, DWORD slot, PCSTR kind)
{
    char message[160];
    BOOL terminated = TerminateThread(thread, 1);
    _snprintf(message, sizeof(message), "%s terminate round=%lu slot=%lu thread=%p", kind, round, slot, thread);
    check(terminated, message);
    DWORD result = WaitForSingleObject(thread, 5000);
    _snprintf(message, sizeof(message), "%s wait round=%lu slot=%lu thread=%p result=%lu", kind, round, slot, thread, result);
    check(result == WAIT_OBJECT_0, message);
    return result == WAIT_OBJECT_0;
}

void mainCRTStartup(void)
{
    WCHAR seq_path[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, g_temp_dir) || !GetTempFileNameW(g_temp_dir, L"wbs", 0, seq_path))
        ExitProcess(1);

    /* Phase 1: buffered sequential writes + concurrent flusher while hammer threads are terminated mid-write/flush. */
    g_seq_file = CreateFileW(seq_path, GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(g_seq_file != INVALID_HANDLE_VALUE, "open sequential writeback test file");
    if (g_seq_file != INVALID_HANDLE_VALUE) {
        InterlockedExchange(&g_stop_flusher, 0);
        HANDLE flusher = CreateThread(nullptr, 0, flusher_proc, nullptr, 0, nullptr);
        check(flusher != nullptr, "start concurrent flusher thread");

        HANDLE hammers[2] = {nullptr, nullptr};
        DWORD next_seq = 0;
        BOOL write_ok = TRUE;
        BYTE rec[RECORD_SIZE];

        for (DWORD round = 0; round < HAMMER_ROUNDS && write_ok; round++) {
            for (int k = 0; k < 2; k++)
                hammers[k] = CreateThread(nullptr, 0, wb_hammer_proc, (LPVOID)(ULONG_PTR)(round * 2 + (DWORD)k), 0, nullptr);

            DWORD target = ((round + 1) * RECORD_COUNT) / HAMMER_ROUNDS;
            while (next_seq < target) {
                fill_record(rec, next_seq);
                DWORD written = 0;
                if (!WriteFile(g_seq_file, rec, sizeof(rec), &written, nullptr) || written != sizeof(rec)) {
                    write_ok = FALSE;
                    break;
                }
                next_seq++;
                if ((next_seq & 7u) == 0)
                    Sleep(1);
            }

            for (int k = 0; k < 2; k++) {
                if (hammers[k]) {
                    if (!terminate_and_join(hammers[k], round, (DWORD)k, "writeback hammer"))
                        ExitProcess(1);
                    CloseHandle(hammers[k]);
                    hammers[k] = nullptr;
                }
            }
        }

        InterlockedExchange(&g_stop_flusher, 1);
        if (flusher) {
            char message[128];
            DWORD result = WaitForSingleObject(flusher, 5000);
            _snprintf(message, sizeof(message), "flusher wait thread=%p result=%lu", flusher, result);
            check(result == WAIT_OBJECT_0, message);
            if (result != WAIT_OBJECT_0)
                ExitProcess(1);
            CloseHandle(flusher);
        }

        check(write_ok && next_seq == RECORD_COUNT, "complete all 1500 sequential buffered writes under TerminateThread");
        check(FlushFileBuffers(g_seq_file), "final FlushFileBuffers succeeds");

        /* Verify every single 350-byte record on disk has zero holes and matches byte-for-byte. */
        LARGE_INTEGER zero = {};
        BOOL seek_ok = SetFilePointerEx(g_seq_file, zero, nullptr, FILE_BEGIN);
        DWORD zero_holes = 0, mismatches = 0;
        BYTE got[RECORD_SIZE], expect[RECORD_SIZE];
        for (DWORD seq = 0; seek_ok && seq < RECORD_COUNT; seq++) {
            DWORD rd = 0;
            if (!ReadFile(g_seq_file, got, sizeof(got), &rd, nullptr) || rd != sizeof(got)) {
                mismatches++;
                break;
            }
            BOOL all_zero = TRUE;
            for (DWORD i = 0; i < RECORD_SIZE; i++) {
                if (got[i] != 0) {
                    all_zero = FALSE;
                    break;
                }
            }
            if (all_zero) {
                zero_holes++;
            } else {
                fill_record(expect, seq);
                for (DWORD i = 0; i < RECORD_SIZE; i++) {
                    if (got[i] != expect[i]) {
                        mismatches++;
                        break;
                    }
                }
            }
        }
        check(seek_ok && zero_holes == 0 && mismatches == 0,
              "zero holes and 0 mismatches across 1500 buffered records after TerminateThread contention");
        CloseHandle(g_seq_file);
        g_seq_file = INVALID_HANDLE_VALUE;
    }

    DeleteFileW(seq_path);
    cleanup_hammer_files();

    /* Phase 2: registry writes + flushes while hammer threads are terminated mid-RegSetValueExW/RegFlushKey. */
    HKEY key = nullptr;
    LONG rerr = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MimeTestFastMutexTerminate", 0, nullptr, 0,
                                KEY_READ | KEY_WRITE, nullptr, &key, nullptr);
    check(rerr == ERROR_SUCCESS && key != nullptr, "open test registry key");
    if (rerr == ERROR_SUCCESS && key != nullptr) {
        BOOL reg_ok = TRUE;
        for (DWORD round = 0; round < 20 && reg_ok; round++) {
            HANDLE rh = CreateThread(nullptr, 0, reg_hammer_proc, (LPVOID)(ULONG_PTR)round, 0, nullptr);
            for (DWORD i = 0; i < REG_ROUNDS / 20; i++) {
                DWORD val = round * 100u + i;
                if (RegSetValueExW(key, L"MainSeq", 0, REG_DWORD, (const BYTE *)&val, sizeof(val)) != ERROR_SUCCESS) {
                    reg_ok = FALSE;
                    break;
                }
                if ((i & 3u) == 0 && RegFlushKey(key) != ERROR_SUCCESS) {
                    reg_ok = FALSE;
                    break;
                }
            }
            if (rh) {
                if (!terminate_and_join(rh, round, 0, "registry hammer"))
                    ExitProcess(1);
                CloseHandle(rh);
            }
        }
        DWORD final_val = 0, type = 0, sz = sizeof(final_val);
        LONG qerr = RegQueryValueExW(key, L"MainSeq", nullptr, &type, (BYTE *)&final_val, &sz);
        check(reg_ok && qerr == ERROR_SUCCESS && type == REG_DWORD && final_val == 19u * 100u + (REG_ROUNDS / 20 - 1),
              "registry writes and flushes stay consistent under TerminateThread contention");
        RegCloseKey(key);
        RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\MimeTestFastMutexTerminate");
    }

    if (!failures)
        check(TRUE, "REGRESSION PASS fastmutex-terminate-wb");
    ExitProcess(failures != 0);
}
