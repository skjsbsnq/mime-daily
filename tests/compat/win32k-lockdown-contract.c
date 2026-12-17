/*
 * a child created with the win32k system call disable mitigation must see failed win32k calls as null, not as
 * sign extended NTSTATUS handles, and LoadIconW/CreateDIBSection must fail without dereferencing the missing bits.
 */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/wingdi.h>

int _fltused;
static unsigned failures;

static void check(BOOL ok, const char *what)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, what, lstrlenA(what), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static BOOL locked_child(void)
{
    ULONG policy = 0;
    BOOL queried = GetProcessMitigationPolicy(GetCurrentProcess(), ProcessSystemCallDisablePolicy, &policy,
                                               sizeof(policy));
    check(queried && (policy & 1), "child inherited win32k system call disable");
    check(GetProcessWindowStation() == nullptr, "blocked win32k handle query returns null");

    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = 16;
    info.bmiHeader.biHeight = -16;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *bits = (void *)(ULONG_PTR)0x1234;
    HBITMAP dib = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    check(dib == nullptr, "blocked CreateDIBSection returns null");
    check(bits == (void *)(ULONG_PTR)0x1234, "blocked CreateDIBSection leaves bits untouched");

    HICON icon = LoadIconW(nullptr, (LPCWSTR)(ULONG_PTR)32512 /* IDI_APPLICATION */);
    check(icon == nullptr, "blocked LoadIconW returns null without dereferencing icon bits");
    HANDLE image = LoadImageW(nullptr, (LPCWSTR)(ULONG_PTR)32512, IMAGE_ICON, 32, 32, 0);
    check(image == nullptr, "blocked LoadImageW returns null without dereferencing icon bits");
    return failures == 0;
}

static BOOL has_mark(const WCHAR *text, const WCHAR *mark)
{
    for (; *mark; text++, mark++)
        if (!*text || *text != *mark)
            return FALSE;
    return TRUE;
}

void mainCRTStartup(void)
{
    WCHAR *args = GetCommandLineW();
    BOOL child = FALSE;
    for (WCHAR *p = args; p && *p; p++)
        if (has_mark(p, L"--locked")) {
            child = TRUE;
            break;
        }
    if (child) {
        BOOL ok = locked_child();
        ExitProcess(ok ? 0 : 1);
    }

    BITMAPINFO normal_info = {0};
    normal_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    normal_info.bmiHeader.biWidth = 16;
    normal_info.bmiHeader.biHeight = -16;
    normal_info.bmiHeader.biPlanes = 1;
    normal_info.bmiHeader.biBitCount = 32;
    normal_info.bmiHeader.biCompression = BI_RGB;
    void *normal_bits = nullptr;
    HBITMAP normal_dib = CreateDIBSection(nullptr, &normal_info, DIB_RGB_COLORS, &normal_bits, nullptr, 0);
    check(normal_dib != nullptr && normal_bits != nullptr, "unlocked CreateDIBSection returns a writable bitmap");
    if (normal_dib)
        DeleteObject(normal_dib);
    HICON normal_icon = LoadIconW(nullptr, (LPCWSTR)(ULONG_PTR)32512);
    check(normal_icon != nullptr, "unlocked LoadIconW returns an icon");
    if (normal_icon)
        DestroyIcon(normal_icon);

    ULONG64 mitigation = 1ull << 28; /* win32k system call disable, always on */
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    LPPROC_THREAD_ATTRIBUTE_LIST list = HeapAlloc(GetProcessHeap(), 0, bytes);
    check(list != nullptr, "attribute list storage");
    if (!list)
        ExitProcess(1);
    check(InitializeProcThreadAttributeList(list, 1, 0, &bytes), "attribute list initialized");
    check(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &mitigation, sizeof(mitigation),
                                    nullptr, nullptr),
          "win32k disable creation attribute accepted");

    WCHAR exe[1024], command[1200];
    GetModuleFileNameW(nullptr, exe, RTL_NUMBER_OF(exe));
    wsprintfW(command, L"\"%s\" --locked", exe);
    STARTUPINFOEXW startup = {0};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = list;
    PROCESS_INFORMATION process = {0};
    BOOL started = CreateProcessW(exe, command, nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                                  &startup.StartupInfo, &process);
    check(started, "spawn locked child");
    if (started) {
        DWORD wait = WaitForSingleObject(process.hProcess, 10000);
        DWORD code = 1;
        if (wait != WAIT_OBJECT_0)
            TerminateProcess(process.hProcess, 99);
        GetExitCodeProcess(process.hProcess, &code);
        check(wait == WAIT_OBJECT_0 && code == 0, "locked child completed safely");
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    DeleteProcThreadAttributeList(list);
    HeapFree(GetProcessHeap(), 0, list);
    check(!failures, "REGRESSION PASS win32k-lockdown-contract");
    ExitProcess(failures ? 1 : 0);
}
