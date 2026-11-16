/* x64-only UMS discovery and explicit unsupported-operation regression. */
#include <mime/win32/winbase.h>
static unsigned failures;
static void report(BOOL ok, const char *s)
{
    DWORD n = 0, w; while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, nullptr);
    failures += !ok;
}
typedef BOOL (WINAPI *ONE)(PVOID);
typedef BOOL (WINAPI *CREATE)(PVOID *);
typedef BOOL (WINAPI *DEQUEUE)(PVOID, DWORD, PVOID *);
typedef PVOID (WINAPI *CURRENT)(void);
typedef PVOID (WINAPI *NEXT)(PVOID);
typedef BOOL (WINAPI *EVENT)(PVOID, PHANDLE);
typedef BOOL (WINAPI *QUERY)(PVOID, ULONG, PVOID, ULONG, PULONG);
typedef BOOL (WINAPI *SET)(PVOID, ULONG, PVOID, ULONG);
void mainCRTStartup(void)
{
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll"), base = LoadLibraryW(L"kernelbase.dll");
    const char *names[] = {"CreateUmsCompletionList", "CreateUmsThreadContext", "DeleteUmsCompletionList",
        "DeleteUmsThreadContext", "DequeueUmsCompletionListItems", "EnterUmsSchedulingMode", "ExecuteUmsThread",
        "GetCurrentUmsThread", "GetNextUmsListItem", "GetUmsCompletionListEvent", "GetUmsSystemThreadInformation",
        "QueryUmsThreadInformation", "SetUmsThreadInformation", "UmsThreadYield"};
    FARPROC functions[14];
    for (unsigned i = 0; i < 14; i++) {
        functions[i] = GetProcAddress(kernel, names[i]);
        report(functions[i] && functions[i] == GetProcAddress(base, names[i]), names[i]);
    }
    if (failures) ExitProcess(1);
    for (unsigned round = 0; round < 3; round++) {
        for (unsigned i = 0; i < 14; i++) {
            ULONG_PTR sentinel = 0x12345678;
            DWORD returned = 0x87654321;
            SetLastError(0);
            ULONG_PTR result;
            switch (i) {
            case 0: case 1: result = ((CREATE)functions[i])((PVOID *)&sentinel); break;
            case 4: result = ((DEQUEUE)functions[i])((PVOID)1, INFINITE, (PVOID *)&sentinel); break;
            case 7: result = (ULONG_PTR)((CURRENT)functions[i])(); break;
            case 8: result = (ULONG_PTR)((NEXT)functions[i])((PVOID)1); break;
            case 9: result = ((EVENT)functions[i])((PVOID)1, (PHANDLE)&sentinel); break;
            case 10: result = ((EVENT)functions[i])(GetCurrentThread(), (PHANDLE)&sentinel); break;
            case 11: result = ((QUERY)functions[i])((PVOID)1, 0, &sentinel, sizeof(sentinel), &returned); break;
            case 12: result = ((SET)functions[i])((PVOID)1, 0, &sentinel, sizeof(sentinel)); break;
            default: result = ((ONE)functions[i])((PVOID)1); break;
            }
            report(!result && GetLastError() == ERROR_NOT_SUPPORTED && sentinel == 0x12345678 && returned == 0x87654321,
                   "unsupported operation fails, preserves output, and creates no object");
        }
    }
    /* No unsupported operation may read or write a caller's inaccessible buffer. */
    SetLastError(0);
    report(!((CREATE)functions[0])((PVOID *)1) && GetLastError() == ERROR_NOT_SUPPORTED,
           "unavailable creation does not touch inaccessible output");
    report(!((CREATE)functions[1])(nullptr) && GetLastError() == ERROR_NOT_SUPPORTED,
           "unavailable creation does not touch NULL output");
    report(!failures, "UMS DISCOVERY REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
