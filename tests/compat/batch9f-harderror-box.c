#include <mime/nt.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/winsvc.h>

typedef NTSTATUS (NTAPI *RAISE_ERROR)(NTSTATUS, ULONG, ULONG, ULONG_PTR *, ULONG, ULONG *);
static RAISE_ERROR raise_error;
static unsigned failures;
static const WCHAR service_name[] = L"MimeBatch9HardErrorContract";
static const WCHAR safe_argument[] = L"--batch9-harderror-service";
static const WCHAR service_exe[] = L"C:\\Windows\\Temp\\MimeBatch9HardErrorContract.exe";
static const WCHAR service_result[] = L"C:\\Windows\\Temp\\MimeBatch9HardErrorContract.result";
#ifdef _WIN64
#define WIDTH L"x64"
#else
#define WIDTH L"x86"
#endif
static const WCHAR captions[][60] = {L"Mime hard error cancel " WIDTH, L"Mime hard error OK " WIDTH,
                                    L"Mime hard error no-wait " WIDTH, L"Mime hard error suppressed " WIDTH,
                                    L"Mime hard error timeout " WIDTH, L"Mime hard error session zero " WIDTH};
static const WCHAR body[] = L"Isolated hard error test \u6D4B\u8BD5";

typedef struct CALL {
    const WCHAR *Caption;
    ULONG Option;
    UINT Style;
    DWORD Timeout;
    ULONG Response;
    NTSTATUS Status;
    NTSTATUS RequestStatus;
    BOOL CustomParameters;
    ULONG Count;
    ULONG Mask;
    ULONG_PTR *Parameters;
} CALL;

static void check(BOOL ok, const char *label)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, label, lstrlenA(label), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static void report(const char *label, const WCHAR *text)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, label, lstrlenA(label), nullptr, nullptr);
    if (text) {
        char utf8[2048];
        int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof(utf8), nullptr, nullptr);
        if (n > 1)
            WriteFile(out, utf8, n - 1, nullptr, nullptr);
    }
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
}

static DWORD WINAPI call_error(void *param)
{
    CALL *call = param;
    UNICODE_STRING text = {sizeof(body) - sizeof(WCHAR), sizeof(body), (WCHAR *)body};
    USHORT title_bytes = lstrlenW(call->Caption) * sizeof(WCHAR);
    UNICODE_STRING title = {title_bytes, title_bytes + sizeof(WCHAR), (WCHAR *)call->Caption};
    ULONG_PTR defaults[] = {(ULONG_PTR)&text, (ULONG_PTR)&title, call->Style, call->Timeout};
    ULONG_PTR *parameters = call->CustomParameters ? call->Parameters : defaults;
    ULONG count = call->CustomParameters ? call->Count : ARRAYSIZE(defaults);
    ULONG mask = call->CustomParameters ? call->Mask : 3;
    call->Status = raise_error(call->RequestStatus ? call->RequestStatus : 0x40000018, count, mask, parameters,
                               call->Option,
                               &call->Response);
    return 0;
}

static BOOL verify_process(HWND window)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (!pid || pid == GetCurrentProcessId())
        return FALSE;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return FALSE;
    WCHAR image[MAX_PATH];
    DWORD chars = ARRAYSIZE(image);
    BOOL ok = QueryFullProcessImageNameW(process, 0, image, &chars) &&
              !lstrcmpiW(image, L"C:\\Windows\\System32\\harderror.exe");
    CloseHandle(process);
    return ok;
}

static BOOL CALLBACK match_text(HWND window, LPARAM found)
{
    WCHAR text[128];
    if (GetWindowTextW(window, text, ARRAYSIZE(text)) && !lstrcmpW(text, body)) {
        *(BOOL *)found = TRUE;
        return FALSE;
    }
    return TRUE;
}

typedef struct CHILD_TEXT {
    WCHAR Text[2048];
    int Length;
} CHILD_TEXT;

static BOOL CALLBACK longest_static_text(HWND window, LPARAM param)
{
    CHILD_TEXT *found = (CHILD_TEXT *)param;
    WCHAR name[32];
    WCHAR text[1024];
    if (GetClassNameW(window, name, ARRAYSIZE(name)) && !lstrcmpW(name, L"Static") &&
        GetWindowTextW(window, text, ARRAYSIZE(text))) {
        int length = lstrlenW(text);
        if (length > found->Length) {
            lstrcpynW(found->Text, text, ARRAYSIZE(found->Text));
            found->Length = length;
        }
    }
    return TRUE;
}

static BOOL dialog_text(HWND window, WCHAR *text)
{
    CHILD_TEXT found = {0};
    EnumChildWindows(window, longest_static_text, (LPARAM)&found);
    lstrcpynW(text, found.Text, 1024);
    WCHAR *tail = text + lstrlenW(text);
    while (tail > text && tail[-1] <= L' ')
        *--tail = 0;
    return found.Length != 0;
}

typedef struct BUTTON_FIND {
    const WCHAR *Text;
    HWND Window;
} BUTTON_FIND;

static BOOL CALLBACK find_button(HWND window, LPARAM param)
{
    BUTTON_FIND *found = (BUTTON_FIND *)param;
    WCHAR name[32], text[64];
    if (GetClassNameW(window, name, ARRAYSIZE(name)) && !lstrcmpW(name, L"Button") &&
        GetWindowTextW(window, text, ARRAYSIZE(text)) && !lstrcmpW(text, found->Text)) {
        found->Window = window;
        return FALSE;
    }
    return TRUE;
}

static HWND button_named(HWND window, const WCHAR *text)
{
    BUTTON_FIND found = {.Text = text};
    EnumChildWindows(window, find_button, (LPARAM)&found);
    return found.Window;
}

static HWND await_window(const WCHAR *caption, unsigned tries, unsigned delay)
{
    /* Dialog creation publishes the caption before its controls. ShowWindow
       follows WM_INITDIALOG; inspect the actual visible notification. */
    HWND window = nullptr;
    for (unsigned i = 0; !window && i < tries; ++i) {
        window = FindWindowW(nullptr, caption);
        if (window && !IsWindowVisible(window))
            window = nullptr;
        if (!window)
            Sleep(delay);
    }
    return window;
}

typedef struct TITLED_WINDOW {
    const WCHAR *Title;
    HWND Window;
} TITLED_WINDOW;

static BOOL CALLBACK find_titled_window(HWND window, LPARAM param)
{
    TITLED_WINDOW *found = (TITLED_WINDOW *)param;
    WCHAR name[64], text[256];
    if (IsWindowVisible(window) && GetClassNameW(window, name, ARRAYSIZE(name)) && !lstrcmpW(name, L"#32770") &&
        GetWindowTextW(window, text, ARRAYSIZE(text)) && wcsstr(text, found->Title) && verify_process(window)) {
        found->Window = window;
        return FALSE;
    }
    return TRUE;
}

static HWND await_titled_window(const WCHAR *title, unsigned tries, unsigned delay)
{
    TITLED_WINDOW found = {.Title = title};
    for (unsigned i = 0; !found.Window && i < tries; ++i) {
        EnumWindows(find_titled_window, (LPARAM)&found);
        if (!found.Window)
            Sleep(delay);
    }
    return found.Window;
}

static void remove_title(WCHAR *message)
{
    if (message[0] == L'{') {
        WCHAR *end = message;
        while (*end && *end != L'}')
            end++;
        if (*end == L'}') {
            end++;
            while (*end && *end <= L' ')
                end++;
            for (WCHAR *out = message; (*out++ = *end++);) {}
        }
    }
    WCHAR *tail = message + lstrlenW(message);
    while (tail > message && tail[-1] <= L' ')
        *--tail = 0;
}

static void message_title(const WCHAR *message, WCHAR *title, int chars)
{
    title[0] = 0;
    if (message[0] != L'{')
        return;
    const WCHAR *end = wcschr(message + 1, L'}');
    if (!end)
        return;
    int n = (int)(end - message - 1);
    if (n >= chars)
        n = chars - 1;
    memcpy(title, message + 1, n * sizeof(WCHAR));
    title[n] = 0;
}

static void replace_all(WCHAR *text, const WCHAR *needle, const WCHAR *value)
{
    WCHAR out[1024];
    WCHAR *at = text;
    WCHAR *to = out;
    int needle_length = lstrlenW(needle);
    while (*at) {
        if (!wcsncmp(at, needle, needle_length)) {
            for (const WCHAR *v = value; *v && to < out + ARRAYSIZE(out) - 1;)
                *to++ = *v++;
            at += needle_length;
        } else {
            *to++ = *at++;
        }
    }
    *to = 0;
    lstrcpyW(text, out);
}

static void text_case(const WCHAR *caption, NTSTATUS status, ULONG count, ULONG mask, ULONG_PTR *parameters,
                      const WCHAR *expected, const WCHAR *title, ULONG option, ULONG expected_response)
{
    ULONG_PTR empty = 0;
    if (!parameters)
        parameters = &empty;
    CALL call = {.Caption = caption, .Option = option, .Style = 0, .Timeout = 6000, .Response = 99,
                 .Status = (NTSTATUS)0x80000000, .RequestStatus = status, .CustomParameters = TRUE, .Count = count,
                 .Mask = mask, .Parameters = parameters};
    HANDLE thread = CreateThread(nullptr, 0, call_error, &call, 0, nullptr);
    check(thread != nullptr, "start message text caller");
    if (!thread)
        return;
    HWND window = await_titled_window(title, 400, 10);
    check(window != nullptr, "hard error message text window appears");
    WCHAR text[1024];
    check(window && dialog_text(window, text), "hard error message body is readable");
    if (window && lstrcmpW(text, expected)) {
        report("EXPECTED ", expected);
        report("ACTUAL   ", text);
    }
    check(window && !lstrcmpW(text, expected), "hard error body matches ntdll message table text");
    if (window) {
        HWND ok = button_named(window, L"OK");
        check(ok != nullptr, "message text box has its expected OK button");
        if (ok)
            PostMessageW(ok, BM_CLICK, 0, 0);
    }
    if (WaitForSingleObject(thread, 8000) != WAIT_OBJECT_0) {
        check(FALSE, "message text caller returns after OK");
        ExitProcess(1);
    }
    CloseHandle(thread);
    check(call.Status == 0 && call.Response == expected_response, "message text box returns the OK response");
}

static void visible_case(unsigned test, ULONG option, UINT style, ULONG expected)
{
    CALL call = {.Caption = captions[test], .Option = option, .Style = style,
                 .Timeout = 5000, .Response = 99, .Status = (NTSTATUS)0x80000000};
    HANDLE thread = CreateThread(nullptr, 0, call_error, &call, 0, nullptr);
    check(thread != nullptr, "start isolated caller");
    if (!thread)
        return;
    HWND window = await_window(call.Caption, 400, 10);
    check(window && verify_process(window), "real hard error window belongs to independent System32 helper");
    if (window) {
        BOOL text_ok = FALSE;
        EnumChildWindows(window, match_text, (LPARAM)&text_ok);
        check(text_ok, "user sees exact Unicode notification body");
        if (option == 7)
            check(WaitForSingleObject(thread, 1000) == WAIT_OBJECT_0,
                  "OkNoWait returns while popup remains open");
        else
            check(WaitForSingleObject(thread, 0) == WAIT_TIMEOUT,
                  "synchronous caller waits while popup is open");
        HWND control = button_named(window, (option == 1 || option == 7) ? L"OK" : L"Cancel");
        check(control != nullptr, "expected response button exists");
        if (control)
            PostMessageW(control, BM_CLICK, 0, 0);
    }
    if (WaitForSingleObject(thread, 7000) != WAIT_OBJECT_0) {
        check(FALSE, "caller finishes after response");
        ExitProcess(1);
    }
    CloseHandle(thread);
    check(call.Status == 0 && call.Response == expected, "button maps to expected NtRaiseHardError response");
    for (unsigned i = 0; i < 120 && FindWindowW(nullptr, call.Caption); ++i)
        Sleep(10);
}

static void message_table_cases(void)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    WCHAR message[1024] = {0};
    WCHAR title[128];
    check(FormatMessageW(FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS, ntdll,
                         (DWORD)0xC0000022, 0, message, ARRAYSIZE(message), nullptr) != 0,
          "ntdll words STATUS_ACCESS_DENIED");
    message_title(message, title, ARRAYSIZE(title));
    remove_title(message);
    text_case(L"Mime hard error access denied " WIDTH, (NTSTATUS)0xC0000022, 0, 0, nullptr, message, title, 1, 6);

    const WCHAR image_text[] = L"MimeBatch9BadImage";
    UNICODE_STRING image = {sizeof(image_text) - sizeof(WCHAR), sizeof(image_text), (WCHAR *)image_text};
    ULONG_PTR image_parameter[] = {(ULONG_PTR)&image};
    WCHAR image_message[1024] = {0};
    check(FormatMessageW(FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS, ntdll,
                         (DWORD)0xC00002D1, 0, image_message, ARRAYSIZE(image_message), nullptr) != 0,
          "ntdll words STATUS_SYSTEM_IMAGE_BAD_SIGNATURE with its image");
    message_title(image_message, title, ARRAYSIZE(title));
    remove_title(image_message);
    replace_all(image_message, L"%1", image_text);
    replace_all(image_message, L"%s", image_text);
    text_case(L"Mime hard error bad image " WIDTH, (NTSTATUS)0xC00002D1, 1, 1, image_parameter, image_message, title,
              1, 6);
}

static void debugger_ordered_exception(void)
{
    const WCHAR caption[] = L"Mime hard error unhandled exception " WIDTH;
    WCHAR raw[1024] = {0}, title[128];
    FormatMessageW(FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS, GetModuleHandleW(L"ntdll.dll"),
                   (DWORD)0xC0000144, 0, raw, ARRAYSIZE(raw), nullptr);
    message_title(raw, title, ARRAYSIZE(title));
    CALL call = {.Caption = caption, .Option = 2, .Style = 0, .Timeout = 6000, .Response = 99,
                 .Status = (NTSTATUS)0x80000000, .RequestStatus = (NTSTATUS)0xC0000144};
    ULONG_PTR parameters[] = {0xC0000005u, 0x1234, 0, 0x5678};
    call.CustomParameters = TRUE;
    call.Count = ARRAYSIZE(parameters);
    call.Mask = 0;
    call.Parameters = parameters;
    HANDLE thread = CreateThread(nullptr, 0, call_error, &call, 0, nullptr);
    check(thread != nullptr, "start unhandled exception caller");
    if (!thread)
        return;
    HWND window = await_titled_window(title, 400, 10);
    check(window != nullptr, "unhandled exception box appears");
    WCHAR text[1024];
    check(window && dialog_text(window, text), "unhandled exception body is readable");
    check(window && wcsstr(text, L"The instruction at") && wcsstr(text, L"1234") &&
              wcsstr(text, L"5678") && wcsstr(text, L"read") &&
              wcsstr(text, L"Click on OK to terminate the program") &&
              wcsstr(text, L"Click on CANCEL to debug the program"),
          "access violation uses its message, access kind and OK/CANCEL debug line");
    if (window) {
        HWND cancel = button_named(window, L"Cancel");
        check(cancel != nullptr, "unhandled exception box offers CANCEL for a debugger");
        if (cancel)
            PostMessageW(cancel, BM_CLICK, 0, 0);
    }
    check(WaitForSingleObject(thread, 8000) == WAIT_OBJECT_0, "unhandled exception caller returns");
    CloseHandle(thread);
    check(call.Status == 0 && call.Response == 3, "unhandled exception CANCEL maps to response 3");
}

static void vdm_hard_error(void)
{
    const WCHAR caption[] = L"Mime hard error vdm " WIDTH;
    const WCHAR text[] = L"MimeBatch9VdmText";
    CALL call = {.Caption = caption, .Option = 1, .Style = 0, .Timeout = 6000, .Response = 99,
                 .Status = (NTSTATUS)0x80000000, .RequestStatus = (NTSTATUS)0xC000021D};
    UNICODE_STRING body_string = {sizeof(text) - sizeof(WCHAR), sizeof(text), (WCHAR *)text};
    UNICODE_STRING title_string = {sizeof(caption) - sizeof(WCHAR), sizeof(caption), (WCHAR *)caption};
    ULONG_PTR parameters[] = {0, 0, (ULONG_PTR)&title_string, (ULONG_PTR)&body_string, 0};
    call.CustomParameters = TRUE;
    call.Count = ARRAYSIZE(parameters);
    call.Mask = 12;
    call.Parameters = parameters;
    HANDLE thread = CreateThread(nullptr, 0, call_error, &call, 0, nullptr);
    check(thread != nullptr, "start VDM hard error caller");
    if (!thread)
        return;
    HWND window = await_window(caption, 400, 10);
    check(window != nullptr, "VDM hard error box appears");
    WCHAR shown[1024];
    check(window && dialog_text(window, shown), "VDM hard error body is readable");
    check(window && !lstrcmpW(shown, text), "VDM hard error keeps the title and body of its message");
    if (window) {
        check(button_named(window, L"OK") != nullptr && button_named(window, L"Cancel") == nullptr,
              "VDM hard error is the single-button box of a 64-bit system");
        HWND ok = button_named(window, L"OK");
        if (ok)
            PostMessageW(ok, BM_CLICK, 0, 0);
    }
    check(WaitForSingleObject(thread, 8000) == WAIT_OBJECT_0, "VDM hard error caller returns");
    CloseHandle(thread);
    check(call.Status == 0 && call.Response == 6, "VDM hard error OK maps to response 6");
}

static void error_mode_cases(void)
{
    HKEY key = nullptr;
    DWORD previous = 0, previous_type = 0, previous_size = sizeof(previous);
    LONG open_status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"System\\CurrentControlSet\\Control\\Windows", 0,
                                     KEY_QUERY_VALUE | KEY_SET_VALUE, &key);
    if (open_status != ERROR_SUCCESS) {
        DWORD disposition = 0;
        open_status = RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"System\\CurrentControlSet\\Control\\Windows", 0, nullptr,
                                      REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key,
                                      &disposition);
    }
    BOOL opened = open_status == ERROR_SUCCESS;
    BOOL saved = opened && RegQueryValueExW(key, L"ErrorMode", nullptr, &previous_type, (BYTE *)&previous,
                                            &previous_size) == ERROR_SUCCESS && previous_type == REG_DWORD;
    check(opened, "open ErrorMode registry value");
    if (!saved)
        previous = 0;
    DWORD mode = 2;
    check(opened && RegSetValueExW(key, L"ErrorMode", 0, REG_DWORD, (const BYTE *)&mode, sizeof(mode)) == ERROR_SUCCESS,
          "set ErrorMode to suppress all system error boxes");
    CALL silent = {.Caption = L"Mime hard error mode two " WIDTH, .Option = 1, .Style = 0, .Timeout = 6000,
                   .Response = 99, .Status = (NTSTATUS)0x80000000, .RequestStatus = (NTSTATUS)0xC0000022};
    ULONGLONG start = GetTickCount64();
    call_error(&silent);
    check(silent.Status == 0 && silent.Response == 6 && !FindWindowW(nullptr, silent.Caption) &&
              GetTickCount64() - start < 2500,
          "ErrorMode 2 returns the OK default without a box");
    mode = 1;
    if (opened)
        RegSetValueExW(key, L"ErrorMode", 0, REG_DWORD, (const BYTE *)&mode, sizeof(mode));
    const WCHAR caption[] = L"Mime hard error mode one " WIDTH;
    CALL shown = {.Caption = caption, .Option = 1, .Style = 0, .Timeout = 6000, .Response = 99,
                  .Status = (NTSTATUS)0x80000000, .RequestStatus = (NTSTATUS)0xC0000022};
    HANDLE thread = CreateThread(nullptr, 0, call_error, &shown, 0, nullptr);
    HWND window = thread ? await_titled_window(L"Access Denied", 400, 10) : nullptr;
    check(window != nullptr, "ErrorMode 1 still shows a system error that names its image");
    if (window) {
        HWND ok = button_named(window, L"OK");
        if (ok)
            PostMessageW(ok, BM_CLICK, 0, 0);
    }
    if (thread) {
        WaitForSingleObject(thread, 8000);
        CloseHandle(thread);
    }
    check(shown.Status == 0 && shown.Response == 6, "normal hard error box completes after ErrorMode reset");
    if (opened) {
        if (saved)
            RegSetValueExW(key, L"ErrorMode", 0, previous_type, (const BYTE *)&previous, previous_size);
        else
            RegDeleteValueW(key, L"ErrorMode");
        RegCloseKey(key);
    }
}

static void fallback_when_hidden(void)
{
    CALL timeout = {.Caption = captions[4], .Option = 2, .Style = MB_OKCANCEL, .Timeout = 800, .Response = 99};
    HANDLE thread = CreateThread(nullptr, 0, call_error, &timeout, 0, nullptr);
    check(thread != nullptr, "start no-response timeout case");
    if (!thread)
        return;
    BOOL visible = FALSE;
    for (unsigned i = 0; i < 70; ++i) {
        if (FindWindowW(nullptr, timeout.Caption)) {
            visible = TRUE;
            break;
        }
        Sleep(10);
    }
    check(visible, "timed notification appears without any control input");
    BOOL finished = WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0;
    check(finished, "timed notification closes itself");
    if (!finished)
        ExitProcess(1);
    check(timeout.Status == 0 && timeout.Response == 6 && !FindWindowW(nullptr, timeout.Caption),
          "timeout reports the default response and removes popup");
    CloseHandle(thread);
}

static void service_test_entry(void)
{
    CALL call = {.Caption = captions[5], .Option = 2, .Style = MB_OKCANCEL, .Timeout = 4000, .Response = 99};
    DWORD session = ~0u;
    ULONGLONG start = GetTickCount64();
    call_error(&call);
    BOOL passed = ProcessIdToSessionId(GetCurrentProcessId(), &session) && !session &&
                  call.Status == 0 && call.Response == 6 && GetTickCount64() - start < 1500 &&
                  !FindWindowW(nullptr, call.Caption);
    HANDLE file = CreateFileW(service_result, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(file, &passed, sizeof(passed), &written, nullptr);
        CloseHandle(file);
    }
    ExitProcess(passed ? 0 : 1);
}

static void test_noninteractive_session(void)
{
    WCHAR exe[MAX_PATH], command[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    CreateDirectoryW(L"C:\\Windows\\Temp", nullptr);
    BOOL copied = CopyFileW(exe, service_exe, TRUE);
    check(copied, "copy contract executable for disposable System session");
    if (!copied)
        return;
    lstrcpyW(command, L"\"");
    lstrcatW(command, service_exe);
    lstrcatW(command, L"\" ");
    lstrcatW(command, safe_argument);
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    SC_HANDLE service = manager ? CreateServiceW(manager, service_name, service_name, SERVICE_ALL_ACCESS,
                                                SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                                command, nullptr, nullptr, nullptr, nullptr, nullptr) : nullptr;
    check(service != nullptr, "install disposable session 0 fixture in isolated SCM");
    if (service)
        StartServiceW(service, 0, nullptr);
    BOOL passed = FALSE, reported = FALSE;
    for (unsigned n = 0; service && n < 100; ++n) {
        HANDLE file = CreateFileW(service_result, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD received = 0;
            reported = ReadFile(file, &passed, sizeof(passed), &received, nullptr) && received == sizeof(passed);
            CloseHandle(file);
            if (reported)
                break;
        }
        Sleep(20);
    }
    check(reported && passed, "actual session 0 returns default response promptly without a popup");
    if (service) {
        DeleteService(service);
        CloseServiceHandle(service);
    }
    if (manager)
        CloseServiceHandle(manager);
    DeleteFileW(service_result);
    DeleteFileW(service_exe);
}

void mainCRTStartup(void)
{
    raise_error = (RAISE_ERROR)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtRaiseHardError");
    LPCWSTR args = GetCommandLineW();
    LPCWSTR tail = args + lstrlenW(args);
    while (tail > args && tail[-1] != L' ')
        --tail;
    if (raise_error && !lstrcmpW(tail, safe_argument))
        service_test_entry();
    check(raise_error != nullptr, "native hard error entry");
    if (!raise_error)
        ExitProcess(1);
    visible_case(0, 2, MB_OKCANCEL | MB_ICONERROR, 3);
    visible_case(1, 1, MB_OK | MB_ICONINFORMATION, 6);
    visible_case(2, 7, MB_OK | MB_ICONINFORMATION, 6);
    message_table_cases();
    debugger_ordered_exception();
    vdm_hard_error();
    error_mode_cases();

    fallback_when_hidden();
    test_noninteractive_session();
    UINT previous = SetErrorMode(SEM_FAILCRITICALERRORS);
    CALL silent = {.Caption = captions[3], .Option = 2, .Style = MB_OKCANCEL, .Response = 99};
    call_error(&silent);
    check(silent.Status == 0 && silent.Response == 0 && !FindWindowW(nullptr, silent.Caption),
          "process suppression remains effective without a popup");
    SetErrorMode(previous);
    check(!failures, "BATCH9F HARD ERROR BOX REGRESSION PASS");
    ExitProcess(failures != 0);
}
