#include <mime/win32/winbase.h>
#include <mime/win32/winerror.h>

#define FSCTL_SET_SPARSE 0x000900c4u
#define FSCTL_SET_ZERO_DATA 0x000980c8u
#define PAGE_BYTES 4096

static BYTE initial[PAGE_BYTES], observed[PAGE_BYTES];
static unsigned failures;

static void check(BOOL passed, PCSTR message)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, passed ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, message, lstrlenA(message), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !passed;
}

static void update_file(HANDLE file, BOOL short_write)
{
    DWORD count;
    for (unsigned i = 0; i < PAGE_BYTES; ++i)
        initial[i] = (BYTE)(1 + i % 251);
    check(WriteFile(file, initial, sizeof(initial), &count, nullptr) && count == sizeof(initial),
          "initialize all bytes of the test page");
    if (short_write) {
        LARGE_INTEGER start = {0};
        check(SetFilePointerEx(file, start, nullptr, FILE_BEGIN), "position the direct write");
        count = 0;
        BOOL written = WriteFile(file, initial, sizeof(initial), &count, nullptr);
        check(!written && GetLastError() == ERROR_DISK_FULL && count == PAGE_BYTES / 2,
              "direct write reports failure and the committed prefix");
        HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE | SEC_RESERVE, 0, PAGE_BYTES, nullptr);
        BYTE *view = mapping ? MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, PAGE_BYTES) : nullptr;
        check(view != nullptr, "map a copied section for injected short writes");
        if (mapping)
            CloseHandle(mapping);
        if (view) {
            view[37] = initial[37] = 0xee;
            view[4094] = initial[4094] = 0x84;
            BOOL unmapped = UnmapViewOfFile(view);
            check(!unmapped && GetLastError() == ERROR_DISK_FULL, "last unmap reports the short write");
        }
        check(FlushFileBuffers(file), "flush retries the retired section");
        return;
    }
    check(DeviceIoControl(file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &count, nullptr),
          "enable sparse operations on the temporary file");
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE | SEC_RESERVE, 0, PAGE_BYTES, nullptr);
    check(mapping != nullptr, "create writeable section");
    if (!mapping)
        return;
    BYTE *view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 0);
    check(view != nullptr, "map the shared file page");
    if (view) {
        view[37] = initial[37] = 0xf3;
        LARGE_INTEGER range[2] = {{.QuadPart = 128}, {.QuadPart = 512}};
        BOOL zeroed = DeviceIoControl(file, FSCTL_SET_ZERO_DATA, range, sizeof(range),
                                      nullptr, 0, &count, nullptr);
        check(zeroed, "zero part of a dirty copied page");
        BOOL coherent = zeroed;
        for (unsigned i = 128; i < 512; ++i) {
            coherent = coherent && view[i] == 0;
            initial[i] = 0;
        }
        check(coherent && view[37] == initial[37], "copied view sees zeroes and retains adjacent edits");
        view[4094] = initial[4094] = 0x84;
        check(FlushViewOfFile(view, 0), "flush mapped changes");
        check(UnmapViewOfFile(view), "unmap the updated page");
    }
    CloseHandle(mapping);
    check(FlushFileBuffers(file), "flush file before reopening");
}

void mainCRTStartup(void)
{
    WCHAR dir[MAX_PATH], path[MAX_PATH + 16];
    if (!GetTempPathW(MAX_PATH, dir) || !GetTempFileNameW(dir, L"mwb", 0, path))
        ExitProcess(1);
    /* For the short-write cases, set guest MIME_TEST_SHORT_WRITE=1 and host
       MIME_FS_FAULT=.mime-io-short,1,3. The first write initializes the file. */
    WCHAR option[2];
    BOOL short_write = GetEnvironmentVariableW(L"MIME_TEST_SHORT_WRITE", option, ARRAYSIZE(option)) != 0;
    if (short_write) {
        WCHAR fault_path[MAX_PATH + 16];
        lstrcpyW(fault_path, path);
        lstrcatW(fault_path, L".mime-io-short");
        if (!MoveFileExW(path, fault_path, 0)) {
            check(FALSE, "name the file for short-write injection");
            DeleteFileW(path);
            ExitProcess(1);
        }
        lstrcpyW(path, fault_path);
    }
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    check(file != INVALID_HANDLE_VALUE, "open private temporary file");
    if (file != INVALID_HANDLE_VALUE) {
        update_file(file, short_write);
        CloseHandle(file);
        file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
        check(file != INVALID_HANDLE_VALUE, "reopen the flushed file");
        if (file != INVALID_HANDLE_VALUE) {
            HANDLE overwrite = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                           nullptr, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            check(overwrite == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION,
                  "overwrite requires write sharing even when the requested handle only reads");
            if (overwrite != INVALID_HANDLE_VALUE)
                CloseHandle(overwrite);
            DWORD count;
            BOOL same = ReadFile(file, observed, sizeof(observed), &count, nullptr) && count == PAGE_BYTES;
            for (unsigned i = 0; same && i < PAGE_BYTES; ++i)
                same = observed[i] == initial[i];
            check(same, "reopened contents retain the mapped edits and exact accepted zero range");
            CloseHandle(file);
        }
    }
    check(DeleteFileW(path), "release the temporary file");
    if (!failures)
        check(TRUE, "REGRESSION PASS batch25-mapped-writeback");
    ExitProcess(failures != 0);
}
