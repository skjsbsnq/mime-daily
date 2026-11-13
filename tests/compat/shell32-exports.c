#include <mime/win32/winbase.h>

static void out(const char *s) {
    DWORD n = 0, written;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &written, nullptr);
}

void mainCRTStartup(void) {
    HMODULE module = LoadLibraryW(L"shell32.dll");
    if (!module)
        ExitProcess(2);
    const char *names[] = {"ILCreateFromPath", "ILCreateFromPathA", "ILCreateFromPathW"};
    BOOL all = TRUE;
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        BOOL found = GetProcAddress(module, names[i]) != nullptr;
        all &= found;
        out(found ? "PASS " : "FAIL ");
        out(names[i]);
        out("\r\n");
    }
    FreeLibrary(module);
    out(all ? "SHELL32 EXPORT REGRESSION PASS\r\n" : "SHELL32 EXPORT REGRESSION FAIL\r\n");
    ExitProcess(all ? 0 : 1);
}
