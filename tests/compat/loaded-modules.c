#include <mime/win32/winbase.h>

typedef BOOL(WINAPI *CALLBACK_A)(PCSTR, DWORD64, ULONG, PVOID);
typedef BOOL(WINAPI *CALLBACK_W)(PCWSTR, DWORD64, ULONG, PVOID);
typedef BOOL(WINAPI *ENUM_A)(HANDLE, CALLBACK_A, PVOID);
typedef BOOL(WINAPI *ENUM_W)(HANDLE, CALLBACK_W, PVOID);
static unsigned failures;
static ENUM_A enumerate;
static HMODULE self;
#undef memset
void *memset(void *p, int c, SIZE_T n)
{
    volatile unsigned char *b = p;
    for (SIZE_T i = 0; i < n; i++) b[i] = (unsigned char)c;
    return p;
}
static void report(BOOL ok, const char *s)
{
    DWORD w, n = 0;
    while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, nullptr);
    failures += !ok;
}
typedef struct { unsigned Count; BOOL Main, Bad, Stop, Reenter; } CHECK;
static BOOL WINAPI collect_a(PCSTR name, DWORD64 base, ULONG size, PVOID context)
{
    CHECK *c = context;
    c->Count++;
    if (!name || !name[0] || !base || !size) c->Bad = TRUE;
    if (base == (DWORD64)(ULONG_PTR)self) {
        c->Main = TRUE;
        MODULEINFO info;
        if (!K32GetModuleInformation(GetCurrentProcess(), self, &info, sizeof(info)) || size != info.SizeOfImage)
            c->Bad = TRUE;
    }
    if (c->Reenter && c->Count == 1) {
        HMODULE library = LoadLibraryW(L"version.dll");
        CHECK nested = {.Stop = TRUE};
        if (!library || !enumerate(GetCurrentProcess(), collect_a, &nested) || nested.Count != 1 || nested.Bad)
            c->Bad = TRUE;
        if (library) FreeLibrary(library);
    }
    return !c->Stop;
}
static BOOL WINAPI collect_w(PCWSTR name, DWORD64 base, ULONG size, PVOID context)
{
    CHECK *c = context;
    c->Count++;
    if (!name || !name[0] || !base || !size) c->Bad = TRUE;
    if (base == (DWORD64)(ULONG_PTR)self) c->Main = TRUE;
    return !c->Stop;
}
void mainCRTStartup(void)
{
    HMODULE dbg = LoadLibraryW(L"dbghelp.dll");
    enumerate = (ENUM_A)GetProcAddress(dbg, "EnumerateLoadedModulesEx");
    ENUM_A alias = (ENUM_A)GetProcAddress(dbg, "EnumerateLoadedModules64");
    ENUM_W wide = (ENUM_W)GetProcAddress(dbg, "EnumerateLoadedModulesExW");
    ENUM_W walias = (ENUM_W)GetProcAddress(dbg, "EnumerateLoadedModulesW64");
    report(enumerate && alias && wide && walias, "all four unsuffixed module enumeration exports");
    if (!enumerate || !alias || !wide || !walias) ExitProcess(1);
    self = GetModuleHandleW(nullptr);
    CHECK c = {};
    report(enumerate(GetCurrentProcess(), collect_a, &c) && c.Count >= 3 && c.Main && !c.Bad,
           "ANSI enumeration returns real main image, module names, addresses and PE sizes");
    CHECK w = {};
    report(wide(GetCurrentProcess(), collect_w, &w) && w.Count == c.Count && w.Main && !w.Bad,
           "Unicode enumeration matches actual loaded modules");
    CHECK a = {};
    report(alias(GetCurrentProcess(), collect_a, &a) && a.Count == c.Count && a.Main && !a.Bad,
           "64-bit address alias works on either process bitness");
    CHECK wa = {};
    report(walias(GetCurrentProcess(), collect_w, &wa) && wa.Count == c.Count && wa.Main && !wa.Bad,
           "Unicode 64-bit address alias");
    CHECK stop = {.Stop = TRUE};
    report(enumerate(GetCurrentProcess(), collect_a, &stop) && stop.Count == 1 && !stop.Bad,
           "callback FALSE stops immediately without treating cancellation as failure");
    SetLastError(0);
    report(!enumerate(GetCurrentProcess(), nullptr, &c) && GetLastError() == ERROR_INVALID_PARAMETER,
           "reject NULL callback");
    CHECK bad = {};
    report(!enumerate(nullptr, collect_a, &bad) && !bad.Count, "reject NULL process without callbacks");
    report(!enumerate((HANDLE)(ULONG_PTR)0x12345, collect_a, &bad) && !bad.Count,
           "reject invalid process without fictitious empty success");
    HANDLE real = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, GetCurrentProcessId());
    CHECK r = {};
    report(real && enumerate(real, collect_a, &r) && r.Count == c.Count && r.Main && !r.Bad,
           "real current-process handle accepted");
    if (real) CloseHandle(real);
    CHECK nested = {.Reenter = TRUE};
    report(enumerate(GetCurrentProcess(), collect_a, &nested) && nested.Main && !nested.Bad,
           "callbacks can load/unload modules and recursively enumerate");
    for (unsigned i = 0; i < 32; i++) {
        CHECK repeat = {.Stop = TRUE};
        if (!enumerate(GetCurrentProcess(), collect_a, &repeat) || repeat.Count != 1 || repeat.Bad) failures++;
    }
    FreeLibrary(dbg);
    report(!failures, "LOADED MODULES REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
