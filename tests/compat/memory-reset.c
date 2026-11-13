#include <mime/win32/winbase.h>
__declspec(dllimport) DWORD WINAPI DiscardVirtualMemory(PVOID, SIZE_T);
static unsigned failures;
static void out(const char *s) {
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
}
static void check(BOOL ok, const char *name) {
    out(ok ? "PASS " : "FAIL ");
    out(name);
    out("\r\n");
    if (!ok)
        failures++;
}
static void fill(char *p, SIZE_T n, char v) {
    for (SIZE_T i = 0; i < n; i++)
        p[i] = v;
}
static BOOL same(const char *p, SIZE_T n, char v) {
    for (SIZE_T i = 0; i < n; i++)
        if (p[i] != v)
            return FALSE;
    return TRUE;
}
static void shared(void) {
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, 12288, 0);
    check(h != 0, "create pagefile section");
    if (!h)
        return;
    char *a = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 12288),
         *b = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 12288);
    check(a && b, "map two shared views");
    if (!a || !b) {
        if (a)
            UnmapViewOfFile(a);
        if (b)
            UnmapViewOfFile(b);
        CloseHandle(h);
        return;
    }
    fill(a, 4096, 11);
    fill(a + 4096, 4096, 22);
    fill(a + 8192, 4096, 33);
    check(same(b, 4096, 11) && same(b + 4096, 4096, 22), "views share initial data");
    check(VirtualAlloc(a + 4096, 4096, MEM_RESET, PAGE_NOACCESS) == a + 4096, "MEM_RESET accepts pagefile view");
    MEMORY_BASIC_INFORMATION m;
    VirtualQuery(a + 4096, &m, sizeof(m));
    check(m.State == MEM_COMMIT && m.Type == MEM_MAPPED && m.Protect == PAGE_READWRITE,
          "reset retains commitment type protection");
    check(same(a, 4096, 11) && same(b + 8192, 4096, 33), "partial reset preserves outside pages");
    void *undo = VirtualAlloc(a + 4096, 4096, MEM_RESET_UNDO, PAGE_NOACCESS);
    check(!undo || same(a + 4096, 4096, 22), "successful undo never falsely claims intact data");
    fill(a + 4096, 4096, 44);
    check(same(b + 4096, 4096, 44), "reset retains shared writes");
    check(DiscardVirtualMemory(a + 4096, 4096) == 0, "discard accepts pagefile view");
    fill(b + 4096, 4096, 55);
    check(same(a + 4096, 4096, 55), "discard retains cross-view coherence");
    check(!VirtualAlloc(a + 8192, 8192, MEM_RESET, PAGE_READWRITE), "reset rejects crossing view boundary");
    check(same(a, 4096, 11) && same(a + 8192, 4096, 33), "failed reset leaves existing data intact");
    check(DiscardVirtualMemory(a + 1, 4096) != 0 && DiscardVirtualMemory(a, 4095) != 0 &&
              DiscardVirtualMemory(a, 0) != 0,
          "discard rejects unaligned empty ranges");
    DWORD old;
    check(VirtualProtect(a + 4096, 4096, PAGE_READONLY, &old), "protect shared page read-only");
    check(DiscardVirtualMemory(a + 4096, 4096) != 0, "discard rejects read-only memory");
    check(VirtualAlloc(a + 4096, 4096, MEM_RESET, PAGE_READWRITE) == a + 4096,
          "reset ignores valid protection argument");
    VirtualQuery(a + 4096, &m, sizeof(m));
    check(m.Protect == PAGE_READONLY, "reset does not grant write permission");
    VirtualProtect(a + 4096, 4096, PAGE_READWRITE, &old);
    check(UnmapViewOfFile(a) && UnmapViewOfFile(b) && CloseHandle(h), "release shared views and section");
}
static void private_memory(void) {
    char *p = VirtualAlloc(0, 12288, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    check(p != 0, "allocate private control");
    if (!p)
        return;
    fill(p, 12288, 7);
    check(DiscardVirtualMemory(p + 4096, 4096) == 0, "private discard still succeeds");
    MEMORY_BASIC_INFORMATION m;
    VirtualQuery(p + 4096, &m, sizeof(m));
    check(m.State == MEM_COMMIT && m.Type == MEM_PRIVATE && m.Protect == PAGE_READWRITE,
          "private discard keeps valid region");
    check(same(p, 4096, 7) && same(p + 8192, 4096, 7), "private discard leaves neighbors");
    fill(p + 4096, 4096, 9);
    check(VirtualAlloc(p + 4096, 4096, MEM_RESET, PAGE_READONLY) == p + 4096, "private reset still succeeds");
    VirtualFree(p, 0, MEM_RELEASE);
    p = VirtualAlloc(0, 4096, MEM_RESERVE, PAGE_READWRITE);
    check(p && DiscardVirtualMemory(p, 4096) != 0, "discard rejects uncommitted private page");
    if (p)
        VirtualFree(p, 0, MEM_RELEASE);
}
static void file_mapping(void) {
    WCHAR temp[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    if (!GetTempFileNameW(temp, L"mrs", 0, path)) {
        check(FALSE, "create unique test filename");
        return;
    }
    HANDLE f = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, 0);
    if (f == INVALID_HANDLE_VALUE) {
        check(FALSE, "open temporary data file");
        DeleteFileW(path);
        return;
    }
    static char data[4096];
    fill(data, sizeof(data), 61);
    DWORD n;
    check(WriteFile(f, data, sizeof(data), &n, 0) && n == sizeof(data), "write temporary file");
    HANDLE h = CreateFileMappingW(f, 0, PAGE_READWRITE, 0, 4096, 0);
    char *p = h ? MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 4096) : 0;
    check(p != 0, "map disk-backed data");
    if (p) {
        check(!VirtualAlloc(p, 4096, MEM_RESET, PAGE_READWRITE), "reset rejects disk file mapping");
        check(DiscardVirtualMemory(p, 4096) != 0, "discard rejects disk file mapping");
        check(same(p, 4096, 61), "disk mapping unchanged after rejection");
        UnmapViewOfFile(p);
    }
    if (h)
        CloseHandle(h);
    CloseHandle(f);
    check(DeleteFileW(path), "remove only temporary test file");
}
void mainCRTStartup(void) {
    shared();
    private_memory();
    file_mapping();
    out(failures ? "MEMORY RESET REGRESSION FAIL\r\n" : "MEMORY RESET REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
