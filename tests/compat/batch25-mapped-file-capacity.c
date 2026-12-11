#include <mime/win32/winbase.h>

#define MAPPING_COUNT 320
#define ERROR_USER_MAPPED_FILE 1224

static WCHAR paths[MAPPING_COUNT][MAX_PATH];
static void *views[MAPPING_COUNT];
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

static HANDLE open_file(PCWSTR path, DWORD disposition)
{
    return CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
}

static BOOL seed_file(PCWSTR path)
{
    HANDLE file = open_file(path, OPEN_EXISTING);
    if (file == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD written = 0;
    BOOL ok = WriteFile(file, "f", 1, &written, nullptr) && written == 1;
    return CloseHandle(file) && ok;
}

static void *map_file(PCWSTR path)
{
    HANDLE file = open_file(path, OPEN_EXISTING);
    if (file == INVALID_HANDLE_VALUE)
        return nullptr;
    HANDLE section = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!section)
        return nullptr;
    void *view = MapViewOfFile(section, FILE_MAP_READ, 0, 0, 1);
    CloseHandle(section);
    return view;
}

static void check_overwrite(PCWSTR path, BOOL mapped, PCSTR message)
{
    HANDLE file = open_file(path, CREATE_ALWAYS);
    DWORD error = GetLastError();
    if (file == INVALID_HANDLE_VALUE) {
        check(mapped && error == ERROR_USER_MAPPED_FILE, message);
        if (!mapped && error == ERROR_USER_MAPPED_FILE)
            check(FALSE, "unrelated overwrite returned ERROR_USER_MAPPED_FILE");
        return;
    }
    LARGE_INTEGER size;
    check(!mapped && GetFileSizeEx(file, &size) && size.QuadPart == 0, message);
    CloseHandle(file);
}

void mainCRTStartup(void)
{
    WCHAR dir[MAX_PATH], unrelated[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, dir) || !GetTempFileNameW(dir, L"wmx", 0, unrelated))
        ExitProcess(1);
    check(seed_file(unrelated), "create a nonempty file with no mapping");

    unsigned mapped = 0;
    for (; mapped < MAPPING_COUNT; mapped++) {
        if (!GetTempFileNameW(dir, L"wmp", 0, paths[mapped]) || !seed_file(paths[mapped]))
            break;
        views[mapped] = map_file(paths[mapped]);
        if (!views[mapped])
            break;
    }
    check(mapped == MAPPING_COUNT, "hold views of 320 distinct files");
    if (mapped == MAPPING_COUNT) {
        const unsigned last = MAPPING_COUNT - 1;
        void *second = map_file(paths[last]);
        check(second != nullptr, "take another view of the last file");
        check_overwrite(unrelated, FALSE, "overwrite the unrelated file with 320 mapped files");
        check_overwrite(paths[last], TRUE, "retain protection for a file opened beyond 256 mappings");
        check(UnmapViewOfFile(views[last]), "release the first view");
        views[last] = nullptr;
        if (second) {
            check_overwrite(paths[last], TRUE, "retain protection while the second view exists");
            check(UnmapViewOfFile(second), "release the last view");
        }
        check_overwrite(paths[last], FALSE, "overwrite the released file while other files stay mapped");
    }
    for (unsigned i = 0; i < MAPPING_COUNT; i++) {
        if (views[i])
            UnmapViewOfFile(views[i]);
        if (paths[i][0])
            DeleteFileW(paths[i]);
    }
    DeleteFileW(unrelated);
    if (!failures)
        check(TRUE, "REGRESSION PASS batch25-mapped-file-capacity");
    ExitProcess(failures != 0);
}
