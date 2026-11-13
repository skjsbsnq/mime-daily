#include <mime/win32/winbase.h>
static unsigned failures;
static void out(const char *s) {
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
}
static void test(BOOL ok, const char *name) {
    out(ok ? "PASS " : "FAIL ");
    out(name);
    out("\r\n");
    if (!ok)
        failures++;
}
static void check(BOOL ok) {
    if (!ok) {
        out("API FAILURE\r\n");
        ExitProcess(2);
    }
}
static void append(WCHAR *s, const WCHAR *t) {
    while (*s)
        s++;
    while ((*s++ = *t++))
        ;
}
static void number(WCHAR *s, ULONG_PTR n) {
    WCHAR b[32];
    int i = 31;
    b[i] = 0;
    do {
        b[--i] = '0' + n % 10;
        n /= 10;
    } while (n);
    append(s, b + i);
}
static ULONG_PTR parse(const WCHAR **p) {
    while (**p == ' ')
        (*p)++;
    ULONG_PTR n = 0;
    while (**p >= '0' && **p <= '9')
        n = n * 10 + *(*p)++ - '0';
    return n;
}
static const WCHAR *child_args(void) {
    const WCHAR *p = GetCommandLineW();
    for (; *p; p++) {
        const WCHAR *a = p, *b = L"--child ";
        while (*b && *a == *b) {
            a++;
            b++;
        }
        if (!*b)
            return a;
    }
    return 0;
}
static HANDLE nul(BOOL inherit, DWORD access) {
    SECURITY_ATTRIBUTES sa = {sizeof(sa), 0, inherit};
    HANDLE h = CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, 0);
    check(h != INVALID_HANDLE_VALUE);
    return h;
}
static BOOL spawn(HANDLE *list, SIZE_T count, BOOL inherit, BOOL run_child, HANDLE allowed, HANDLE excluded) {
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(0, 1, 0, &bytes);
    LPPROC_THREAD_ATTRIBUTE_LIST a = HeapAlloc(GetProcessHeap(), 0, bytes);
    check(a != 0);
    check(InitializeProcThreadAttributeList(a, 1, 0, &bytes));
    check(UpdateProcThreadAttribute(a, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, count * sizeof(*list), 0, 0));
    WCHAR exe[1024], cmd[1600];
    cmd[0] = 0;
    check(GetModuleFileNameW(0, exe, 1024) != 0);
    append(cmd, L"\"");
    append(cmd, exe);
    append(cmd, L"\" --child ");
    number(cmd, (ULONG_PTR)list[0]);
    append(cmd, L" ");
    number(cmd, (ULONG_PTR)allowed);
    append(cmd, L" ");
    number(cmd, (ULONG_PTR)excluded);
    STARTUPINFOEXW s = {};
    s.StartupInfo.cb = sizeof(s);
    s.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    s.StartupInfo.hStdInput = list[0];
    s.StartupInfo.hStdOutput = list[0];
    s.StartupInfo.hStdError = list[0];
    s.lpAttributeList = a;
    PROCESS_INFORMATION p = {};
    BOOL ok = CreateProcessW(exe, cmd, 0, 0, inherit, EXTENDED_STARTUPINFO_PRESENT | (run_child ? 0 : CREATE_SUSPENDED),
                             0, 0, &s.StartupInfo, &p);
    DWORD err = GetLastError();
    if (ok) {
        if (!run_child)
            check(TerminateProcess(p.hProcess, 0));
        DWORD wait = WaitForSingleObject(p.hProcess, 10000), code = 1;
        if (wait != WAIT_OBJECT_0)
            TerminateProcess(p.hProcess, 99);
        check(GetExitCodeProcess(p.hProcess, &code));
        CloseHandle(p.hThread);
        CloseHandle(p.hProcess);
        if (run_child)
            ok = wait == WAIT_OBJECT_0 && code == 0;
    }
    DeleteProcThreadAttributeList(a);
    HeapFree(GetProcessHeap(), 0, a);
    SetLastError(err);
    return ok;
}
void mainCRTStartup(void) {
    const WCHAR *args = child_args();
    if (args) {
        HANDLE h = (HANDLE)parse(&args), allowed = (HANDLE)parse(&args), secret = (HANDLE)parse(&args);
        DWORD flags, n = 99;
        char c = 'x';
        BOOL ok = GetFileType(h) == FILE_TYPE_CHAR && GetHandleInformation(h, &flags) && ReadFile(h, &c, 1, &n, 0) &&
                  n == 0 && WriteFile(h, &c, 1, &n, 0) && n == 1 && SetEvent(allowed) && !SetEvent(secret);
        ExitProcess(ok ? 0 : 3);
    }
    HANDLE h = nul(TRUE, GENERIC_READ | GENERIC_WRITE), h2 = nul(FALSE, GENERIC_READ | GENERIC_WRITE);
    test(h != h2 && ((ULONG_PTR)h & 3) == 0 && ((ULONG_PTR)h2 & 3) == 0, "distinct aligned kernel handles");
    DWORD flags = 0;
    test(GetHandleInformation(h, &flags) && (flags & HANDLE_FLAG_INHERIT), "inheritable open flag");
    test(GetHandleInformation(h2, &flags) && !(flags & HANDLE_FLAG_INHERIT), "non-inheritable open flag");
    test(GetFileType(h) == FILE_TYPE_CHAR, "NUL reports character device");
    char buf[9] = "discard";
    DWORD n = 99;
    test(ReadFile(h, buf, sizeof(buf), &n, 0) && n == 0, "synchronous read returns EOF");
    test(WriteFile(h, buf, sizeof(buf), &n, 0) && n == sizeof(buf), "write discards all bytes");
    test(FlushFileBuffers(h), "flush succeeds");
    LARGE_INTEGER size;
    test(GetFileSizeEx(h, &size) && size.QuadPart == 0, "NUL size remains zero");
    HANDLE alias = CreateFileW(L"\\\\.\\NUL", GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    test(alias != INVALID_HANDLE_VALUE && GetFileType(alias) == FILE_TYPE_CHAR,
         "device namespace alias opens real NUL");
    if (alias != INVALID_HANDLE_VALUE)
        CloseHandle(alias);
    HANDLE ansi = CreateFileA("nul", GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    test(ansi != INVALID_HANDLE_VALUE && GetFileType(ansi) == FILE_TYPE_CHAR, "ANSI lowercase NUL opens real device");
    if (ansi != INVALID_HANDLE_VALUE)
        CloseHandle(ansi);
    HANDLE async = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, 0);
    check(async != INVALID_HANDLE_VALUE);
    OVERLAPPED ov = {};
    ov.hEvent = CreateEventW(0, TRUE, FALSE, 0);
    check(ov.hEvent != 0);
    test(WriteFile(async, buf, sizeof(buf), &n, &ov) && n == sizeof(buf) &&
             WaitForSingleObject(ov.hEvent, 0) == WAIT_OBJECT_0,
         "overlapped write completes and signals event");
    test(GetOverlappedResult(async, &ov, &n, FALSE) && n == sizeof(buf), "overlapped byte count preserved");
    CloseHandle(ov.hEvent);
    CloseHandle(async);
    HANDLE copy = 0;
    check(DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &copy, 0, TRUE, DUPLICATE_SAME_ACCESS));
    test(copy != h && GetHandleInformation(copy, &flags) && (flags & HANDLE_FLAG_INHERIT),
         "duplicate has independent inheritable handle");
    check(CloseHandle(h));
    test(!GetHandleInformation(h, &flags) && GetLastError() == ERROR_INVALID_HANDLE, "closed original rejected");
    test(WriteFile(copy, buf, 1, &n, 0) && n == 1,
         "duplicate survives closing original"); /* Ordinary handles may carry
                                                    low-bit tags: 15 can alias live
                                                    handle 12. It must not retain
                                                    synthetic NUL duplication. */
    HANDLE legacy_copy = 0;
    BOOL legacy_ok = DuplicateHandle(GetCurrentProcess(), (HANDLE)(ULONG_PTR)15, GetCurrentProcess(), &legacy_copy, 0,
                                     FALSE, DUPLICATE_SAME_ACCESS);
    test(legacy_ok ? (legacy_copy != (HANDLE)(ULONG_PTR)15) : (GetLastError() == ERROR_INVALID_HANDLE),
         "old pseudo value follows ordinary duplication");
    if (legacy_ok)
        CloseHandle(legacy_copy);
    test(!GetHandleInformation((HANDLE)(ULONG_PTR)0x3ffffffc, &flags) && GetLastError() == ERROR_INVALID_HANDLE,
         "nonexistent handle rejected");
    HANDLE read_only = nul(FALSE, GENERIC_READ), write_only = nul(FALSE, GENERIC_WRITE);
    test(!WriteFile(read_only, buf, 1, &n, 0) && GetLastError() == ERROR_ACCESS_DENIED, "read-only NUL denies writes");
    test(!ReadFile(write_only, buf, 1, &n, 0) && GetLastError() == ERROR_ACCESS_DENIED, "write-only NUL denies reads");
    CloseHandle(read_only);
    CloseHandle(write_only);
    SECURITY_ATTRIBUTES sa = {sizeof(sa), 0, TRUE};
    HANDLE event = CreateEventW(&sa, TRUE, FALSE, 0), secret = CreateEventW(&sa, TRUE, FALSE, 0);
    check(event && secret);
    HANDLE list[] = {copy, event};
    test(spawn(list, 2, TRUE, TRUE, event, secret), "child uses NUL and only listed event");
    test(WaitForSingleObject(event, 0) == WAIT_OBJECT_0 && WaitForSingleObject(secret, 0) == WAIT_TIMEOUT,
         "excluded inheritable event does not leak");
    check(ResetEvent(event));
    HANDLE waits[] = {event, copy};
    test(WaitForMultipleObjects(2, waits, FALSE, 0) == WAIT_OBJECT_0 + 1, "wait-any keeps NUL index");
    test(WaitForMultipleObjects(2, waits, TRUE, 0) == WAIT_TIMEOUT, "wait-all still waits for other event");
    check(SetEvent(event));
    test(WaitForMultipleObjects(2, waits, TRUE, 0) == WAIT_OBJECT_0, "wait-all completes when both signaled");
    HANDLE invalid = (HANDLE)(ULONG_PTR)11;
    test(!spawn(&invalid, 1, TRUE, FALSE, 0, 0) && GetLastError() == ERROR_INVALID_PARAMETER,
         "invalid inherited handle rejected");
    test(!spawn(&h2, 1, TRUE, FALSE, 0, 0) && GetLastError() == ERROR_INVALID_PARAMETER,
         "non-inheritable NUL rejected");
    test(!spawn(list, 2, FALSE, FALSE, 0, 0), "handle list without inheritance rejected");
    check(SetHandleInformation(h2, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT));
    test(spawn(&h2, 1, TRUE, FALSE, 0, 0), "enabling NUL inheritance allows creation");
    check(SetHandleInformation(h2, HANDLE_FLAG_INHERIT, 0));
    test(!spawn(&h2, 1, TRUE, FALSE, 0, 0), "disabling inheritance takes effect");
    check(SetHandleInformation(h2, HANDLE_FLAG_PROTECT_FROM_CLOSE, HANDLE_FLAG_PROTECT_FROM_CLOSE));
    test(!CloseHandle(h2), "protect-from-close enforced");
    check(SetHandleInformation(h2, HANDLE_FLAG_PROTECT_FROM_CLOSE, 0));
    check(CloseHandle(h2));
    DWORD before = 0, after = 0;
    check(GetProcessHandleCount(GetCurrentProcess(), &before));
    for (unsigned i = 0; i < 128; i++) {
        HANDLE a = nul(FALSE, GENERIC_READ | GENERIC_WRITE), b = 0;
        check(DuplicateHandle(GetCurrentProcess(), a, GetCurrentProcess(), &b, 0, FALSE, DUPLICATE_SAME_ACCESS));
        check(CloseHandle(a));
        check(CloseHandle(b));
    }
    check(GetProcessHandleCount(GetCurrentProcess(), &after));
    test(before == after, "repeated open/duplicate/close leaks no handles");
    CloseHandle(copy);
    CloseHandle(event);
    CloseHandle(secret);
    out(failures ? "NUL DEVICE REGRESSION FAIL\r\n" : "NUL DEVICE REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
