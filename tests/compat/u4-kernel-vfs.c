#include <mime/ntapi.h>
#include <mime/win32/winbase.h>

static unsigned failures;
static ULONG_PTR pages[131072];

static void check(BOOL ok, const char *what)
{
    DWORD n;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(h, ok ? "PASS " : "FAIL ", 5, &n, nullptr);
    WriteFile(h, what, lstrlenA(what), &n, nullptr);
    WriteFile(h, "\r\n", 2, &n, nullptr);
    failures += !ok;
}

static NTSTATUS entry(HANDLE dir, WCHAR *pat, void *out, ULONG len, BOOL restart, IO_STATUS_BLOCK *io)
{
    UNICODE_STRING s = {};
    if (pat) {
        s.Buffer = pat;
        s.Length = s.MaximumLength = (USHORT)(2 * lstrlenW(pat));
    }
    return NtQueryDirectoryFile(dir, nullptr, nullptr, nullptr, io, out, len, FileIdFullDirectoryInformation,
                                TRUE, pat ? &s : nullptr, restart);
}

static void files(void)
{
    WCHAR path[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
    GetTempPathW(MAX_PATH, path);
    lstrcatW(path, L"mime-u4-dir");
    if (!CreateDirectoryW(path, nullptr)) {
        check(FALSE, "create private directory");
        return;
    }
    lstrcatW(lstrcpyW(a, path), L"\\One.TXT");
    lstrcatW(lstrcpyW(b, path), L"\\\u6587.dat");
    HANDLE dir = CreateFileW(path, GENERIC_READ, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    HANDLE file = CreateFileW(a, GENERIC_READ | GENERIC_WRITE, 7, nullptr, CREATE_NEW, 0, nullptr);
    HANDLE other = CreateFileW(b, GENERIC_READ | GENERIC_WRITE, 7, nullptr, CREATE_NEW, 0, nullptr);
    check(dir != INVALID_HANDLE_VALUE && file != INVALID_HANDLE_VALUE && other != INVALID_HANDLE_VALUE, "open fixtures");
    IO_STATUS_BLOCK io = {};
    FILE_INTERNAL_INFORMATION id = {};
    check(!NtQueryInformationFile(file, &io, &id, sizeof(id), FileInternalInformation), "file reference");
    alignas(8) BYTE buf[512];
    memset(buf, 0xa5, sizeof(buf));
    check(entry(dir, L"*.txt", buf, 92, TRUE, &io) == STATUS_BUFFER_OVERFLOW, "short directory buffer");
    NTSTATUS st = entry(dir, nullptr, buf, sizeof(buf), FALSE, &io);
    check(!st && io.Information == 94 && *(ULONG *)(buf + 60) == 14 && *(ULONG *)(buf + 68) == 0 &&
          *(LONGLONG *)(buf + 72) == id.IndexNumber.QuadPart && !memcmp(buf + 80, L"One.TXT", 14) && buf[94] == 0xa5,
          "class 38: aligned ID at 72 and name at 80 after retry");
    check(entry(dir, nullptr, buf, sizeof(buf), FALSE, &io) == STATUS_NO_MORE_FILES, "no duplicate on resume");
    check(!entry(dir, L"?.dat", buf, sizeof(buf), TRUE, &io) && !memcmp(buf + 80, L"\u6587.dat", 10),
          "Unicode wildcard restart");
    check(!entry(dir, L"ONE.txt", buf, sizeof(buf), TRUE, &io) && !memcmp(buf + 80, L"One.TXT", 14),
          "literal preserves actual case");
    check(!entry(dir, L"One.TXT.*.*", buf, sizeof(buf), TRUE, &io) && !memcmp(buf + 80, L"One.TXT", 14),
          "repeated optional extension matches the guest wildcard rule");
    ULONG need = 0, basic[14] = {};
    check(NtQueryObject(file, ObjectNameInformation, buf, sizeof(UNICODE_STRING), &need) == STATUS_BUFFER_OVERFLOW &&
          need > sizeof(UNICODE_STRING), "file name partial header");
    check(!NtQueryObject(file, ObjectBasicInformation, basic, sizeof(basic), nullptr) &&
          !NtQueryObject(file, ObjectTypeInformation, buf, sizeof(buf), &need) && basic[10] == need && need,
          "object type size agrees with native width");
    CloseHandle(other);
    CloseHandle(file);
    CloseHandle(dir);
    DeleteFileW(a);
    DeleteFileW(b);
    RemoveDirectoryW(path);
}

void mainCRTStartup(void)
{
    USHORT a = 0, b = 0;
    WCHAR name[] = L"MimeU4Atom\0suffix";
    check(!NtAddAtom(name, sizeof(name) - 2, &a) && !NtFindAtom(name, 20, &b) && a == b, "atom stops at embedded NUL");
    if (a)
        NtDeleteAtom(a);
    SIZE_T bytes = 0;
    check(NtQueryVirtualMemory(NtCurrentProcess(), nullptr, MemoryWorkingSetInformation, pages, sizeof(ULONG_PTR),
                               &bytes) == STATUS_INFO_LENGTH_MISMATCH && pages[0], "working set sizing");
    check(!NtQueryVirtualMemory(NtCurrentProcess(), nullptr, MemoryWorkingSetInformation, pages, sizeof(pages), &bytes)
          && pages[0] && bytes == (pages[0] + 1) * sizeof(ULONG_PTR), "working set exact byte count");
    files();
    check(!failures, "U4 KERNEL VFS REGRESSION PASS");
    ExitProcess(!!failures);
}
