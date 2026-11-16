/* CREATE_NEW + BACKUP/POSIX semantics + DIRECTORY creates a directory.
 * Exercise the precise combination used by directory-creating ATL clients. */
#include <mime/win32/winbase.h>
#include <mime/win32/winnls.h>

static void out(const char *s) {
    DWORD n = 0, written;
    while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &written, nullptr);
}
static BOOL report(const char *label, BOOL ok) {
    out(ok ? "PASS " : "FAIL "); out(label); out("\r\n"); return ok;
}
static void path(WCHAR *out, const WCHAR *base, const WCHAR *leaf) {
    while (*base) *out++ = *base++;
    *out++ = L'\\';
    while (*leaf) *out++ = *leaf++;
    *out = 0;
}
static BOOL is_dir(const WCHAR *p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}
static BOOL is_file(const WCHAR *p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}
static BOOL remove_entry(const WCHAR *p) {
    DWORD a = GetFileAttributesW(p);
    if (a == INVALID_FILE_ATTRIBUTES) return TRUE;
    return a & FILE_ATTRIBUTE_DIRECTORY ? RemoveDirectoryW(p) : DeleteFileW(p);
}
void mainCRTStartup(void) {
    WCHAR temp[MAX_PATH], root[MAX_PATH], target[MAX_PATH], child[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, temp) || !GetTempFileNameW(temp, L"dcr", 0, root)) ExitProcess(2);
    if (!DeleteFileW(root) || !CreateDirectoryW(root, nullptr)) ExitProcess(2);
    const DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS | FILE_ATTRIBUTE_DIRECTORY;
    BOOL all = TRUE, ok;
    path(target, root, L"wide-directory");
    HANDLE h = CreateFileW(target, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           CREATE_NEW, flags, nullptr);
    ok = h != INVALID_HANDLE_VALUE;
    if (ok) CloseHandle(h);
    all &= report("wide CreateFile creates real directory", ok && is_dir(target));
    if (is_dir(target)) {
        path(child, target, L"child.txt");
        h = CreateFileW(child, GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        ok = h != INVALID_HANDLE_VALUE;
        DWORD n = 0;
        if (ok) { ok = WriteFile(h, "data", 4, &n, nullptr) && n == 4; CloseHandle(h); }
        all &= report("directory accepts real child file", ok && DeleteFileW(child));
        h = CreateFileW(target, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                        CREATE_NEW, flags, nullptr);
        DWORD error = GetLastError();
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        all &= report("existing directory is not replaced", h == INVALID_HANDLE_VALUE &&
                       error == ERROR_FILE_EXISTS && is_dir(target));
    }
    all &= remove_entry(target);
    path(target, root, L"ansi-directory");
    char ansi[MAX_PATH];
    if (!WideCharToMultiByte(CP_ACP, 0, target, -1, ansi, sizeof(ansi), nullptr, nullptr)) ExitProcess(2);
    h = CreateFileA(ansi, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                    CREATE_NEW, flags, nullptr);
    ok = h != INVALID_HANDLE_VALUE;
    if (ok) CloseHandle(h);
    all &= report("ANSI entry point creates directory", ok && is_dir(target));
    all &= remove_entry(target);

    const DWORD controls[] = { flags & ~FILE_FLAG_POSIX_SEMANTICS, flags & ~FILE_FLAG_BACKUP_SEMANTICS,
                               flags & ~FILE_ATTRIBUTE_DIRECTORY };
    for (unsigned int i = 0; i < sizeof(controls) / sizeof(controls[0]); i++) {
        path(target, root, L"control-file");
        h = CreateFileW(target, GENERIC_WRITE, 0, nullptr, CREATE_NEW, controls[i], nullptr);
        ok = h != INVALID_HANDLE_VALUE;
        if (ok) CloseHandle(h);
        all &= report("incomplete directory flags still create ordinary file", ok && is_file(target));
        all &= remove_entry(target);
    }
    path(target, root, L"createfile2-file");
    CREATEFILE2_EXTENDED_PARAMETERS parameters = { .dwSize = sizeof(parameters),
        .dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY,
        .dwFileFlags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS };
    h = CreateFile2(target, GENERIC_WRITE, 0, CREATE_NEW, &parameters);
    ok = h != INVALID_HANDLE_VALUE;
    if (ok) CloseHandle(h);
    all &= report("CreateFile2 strips directory attribute", ok && is_file(target));
    all &= remove_entry(target);
    path(target, root, L"ordinary-file");
    h = CreateFileW(target, GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    ok = h != INVALID_HANDLE_VALUE;
    DWORD written = 0;
    if (ok) { ok = WriteFile(h, "keep", 4, &written, nullptr) && written == 4; CloseHandle(h); }
    h = CreateFileW(target, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                    CREATE_NEW, flags, nullptr);
    DWORD error = GetLastError();
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    HANDLE read = CreateFileW(target, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    char data[4] = {}; DWORD received = 0;
    BOOL preserved = read != INVALID_HANDLE_VALUE && ReadFile(read, data, 4, &received, nullptr) &&
                     received == 4 && data[0] == 'k' && data[1] == 'e' && data[2] == 'e' && data[3] == 'p';
    if (read != INVALID_HANDLE_VALUE) CloseHandle(read);
    all &= report("existing regular file rejected without data loss", ok && h == INVALID_HANDLE_VALUE &&
                   error == ERROR_FILE_EXISTS && is_file(target) && preserved);
    all &= remove_entry(target);
    path(target, root, L"other-disposition");
    h = CreateFileW(target, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, flags, nullptr);
    ok = h != INVALID_HANDLE_VALUE;
    if (ok) CloseHandle(h);
    all &= report("CREATE_ALWAYS remains ordinary file creation", ok && is_file(target));
    all &= remove_entry(target);
    path(target, root, L"missing-parent");
    path(child, target, L"directory");
    h = CreateFileW(child, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                    CREATE_NEW, flags, nullptr);
    error = GetLastError();
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    all &= report("missing parent remains rejected", h == INVALID_HANDLE_VALUE &&
                   error == ERROR_PATH_NOT_FOUND && GetFileAttributesW(target) == INVALID_FILE_ATTRIBUTES);
    all &= RemoveDirectoryW(root);
    out(all ? "DIRECTORY CREATE REGRESSION PASS\r\n" : "DIRECTORY CREATE REGRESSION FAIL\r\n");
    ExitProcess(all ? 0 : 1);
}
