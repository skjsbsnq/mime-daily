#include <mime/win32/winbase.h>

static void out(const char *s) {
    DWORD length = 0, written;
    while (s[length])
        length++;
    WriteFile(GetStdHandle((DWORD)-11), s, length, &written, nullptr);
}

static BOOL contents(const WCHAR *path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    char data[64] = {};
    DWORD read = 0;
    const char expected[] = "shared log\r\n";
    BOOL ok = ReadFile(h, data, sizeof(data), &read, nullptr) && read == sizeof(expected) - 1;
    for (DWORD i = 0; ok && i < read; i++)
        ok = data[i] == expected[i];
    CloseHandle(h);
    return ok;
}

void mainCRTStartup(void) {
    WCHAR temp[MAX_PATH], source[MAX_PATH], destination[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, temp) || !GetTempFileNameW(temp, L"cps", 0, source))
        ExitProcess(2);
    if (!GetTempFileNameW(temp, L"cpd", 0, destination)) {
        DeleteFileW(source);
        ExitProcess(2);
    }
    BOOL all = TRUE;
    DWORD written = 0;
    HANDLE h = CreateFileW(source, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DeleteFileW(source);
        DeleteFileW(destination);
        ExitProcess(2);
    }
    all &= WriteFile(h, "shared log\r\n", 12, &written, nullptr) && written == 12 && FlushFileBuffers(h);
    BOOL ok = CopyFileW(source, destination, FALSE) && contents(destination);
    out(ok ? "PASS shared writable source\r\n" : "FAIL shared writable source\r\n");
    all &= ok;
    CloseHandle(h);

    h = CreateFileW(source, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        ok = !CopyFileW(source, destination, FALSE) && GetLastError() == ERROR_SHARING_VIOLATION;
        out(ok ? "PASS exclusive source rejected\r\n" : "FAIL exclusive source rejected\r\n");
        all &= ok;
        CloseHandle(h);
    } else {
        all = FALSE;
    }
    h = CreateFileW(destination, GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        ok = !CopyFileW(source, destination, FALSE) && GetLastError() == ERROR_SHARING_VIOLATION;
        out(ok ? "PASS destination sharing restrictions\r\n" : "FAIL destination sharing restrictions\r\n");
        all &= ok;
        CloseHandle(h);
    } else {
        all = FALSE;
    }
    all &= contents(destination);
    all &= DeleteFileW(source);
    all &= DeleteFileW(destination);
    out(all ? "COPY REGRESSION PASS\r\n" : "COPY REGRESSION FAIL\r\n");
    ExitProcess(all ? 0 : 1);
}
