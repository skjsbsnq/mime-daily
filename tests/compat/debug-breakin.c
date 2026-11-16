#include <mime/win32/winbase.h>
#include <mime/ntrtl.h>

/* Test the native thread entry, not DebugActiveProcess/debug-object support. */
typedef void (NTAPI *BREAKIN)(PVOID);
static BREAKIN breakin;
static unsigned failures;
static volatile LONG returned, breakpoints;
static DWORD debug_thread;

static void report(BOOL ok, const char *name)
{
    DWORD written, length = 0;
    const char *prefix = ok ? "PASS " : "FAIL ";
    WriteFile(GetStdHandle((DWORD)-11), prefix, 5, &written, nullptr);
    while (name[length]) length++;
    WriteFile(GetStdHandle((DWORD)-11), name, length, &written, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static DWORD WINAPI worker(PVOID context)
{
    breakin(context);
    returned++;
    return 0xBAD;
}

static LONG CALLBACK exception(PEXCEPTION_POINTERS info)
{
    if (info->ExceptionRecord->ExceptionCode != STATUS_BREAKPOINT ||
        GetCurrentThreadId() != debug_thread)
        return EXCEPTION_CONTINUE_SEARCH;
    breakpoints++;
    /* int3's resumed PC can already be past the instruction. */
#if defined(__x86_64__)
    if (info->ContextRecord->Rip == (ULONG_PTR)info->ExceptionRecord->ExceptionAddress)
        info->ContextRecord->Rip++;
#elif defined(__i386__)
    if (info->ContextRecord->Eip == (ULONG_PTR)info->ExceptionRecord->ExceptionAddress)
        info->ContextRecord->Eip++;
#endif
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void run_worker(BOOL debugged, PVOID context)
{
    PPEB peb = NtCurrentPeb();
    BOOLEAN original = peb->BeingDebugged;
    returned = breakpoints = 0;
    HANDLE thread = CreateThread(nullptr, 0, worker, context, CREATE_SUSPENDED, &debug_thread);
    report(thread != nullptr, "create isolated remote-breakin worker");
    if (!thread) return;
    peb->BeingDebugged = (BOOLEAN)debugged;
    DWORD resume = ResumeThread(thread);
    DWORD wait = resume == (DWORD)-1 ? WAIT_FAILED : WaitForSingleObject(thread, 5000);
    peb->BeingDebugged = original;
    report(resume == 1 && wait == WAIT_OBJECT_0, "remote-breakin thread completes without killing process");
    if (wait != WAIT_OBJECT_0) ExitProcess(2);
    DWORD code = 0xBAD;
    report(GetExitCodeThread(thread, &code) && code == 0, "remote-breakin exits its thread with STATUS_SUCCESS");
    report(returned == 0, "native entry never returns to its caller");
    report(breakpoints == (debugged ? 1 : 0), debugged ?
           "debugged branch delivers one real breakpoint" :
           "non-debugged branch does not raise a breakpoint");
    report(CloseHandle(thread), "worker handle closes normally");
}

void mainCRTStartup(void)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    breakin = (BREAKIN)GetProcAddress(ntdll, "DbgUiRemoteBreakin");
    report(breakin != nullptr, "ntdll exports unsuffixed DbgUiRemoteBreakin");
    if (!breakin) ExitProcess(1);
    report(breakin == DbgUiRemoteBreakin, "static import and dynamic lookup have the same entry identity");
    PVOID handler = AddVectoredExceptionHandler(1, exception);
    report(handler != nullptr, "install breakpoint observer");
    if (!handler) ExitProcess(2);
    run_worker(FALSE, nullptr);
    run_worker(FALSE, (PVOID)(ULONG_PTR)1); /* context is unused, not dereferenced */
    run_worker(TRUE, nullptr); /* synthetic PEB flag; no real debugger is claimed */
    report(RemoveVectoredExceptionHandler(handler) != 0, "remove breakpoint observer");
    report(!failures, "DEBUG BREAKIN REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
