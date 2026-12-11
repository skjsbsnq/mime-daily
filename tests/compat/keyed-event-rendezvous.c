#include <mime/win32/winbase.h>
#include <mime/ntapi.h>

typedef NTSTATUS (NTAPI *CreateKeyed)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, ULONG);
typedef NTSTATUS (NTAPI *OpenKeyed)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
typedef NTSTATUS (NTAPI *KeyedCall)(HANDLE, PVOID, BOOLEAN, PLARGE_INTEGER);

static CreateKeyed create_keyed;
static OpenKeyed open_keyed;
static KeyedCall wait_keyed, release_keyed;
static unsigned failures;
static PVOID const key = (PVOID)2;
static DECLSPEC_ALIGN(8) UCHAR processes[1024 * 1024];

static void check(BOOL pass, const char *label)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, pass ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, label, lstrlenA(label), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !pass;
}

typedef struct {
    HANDLE object;
    KeyedCall call;
    BOOLEAN alertable;
    NTSTATUS result;
    BOOL apc_ran;
} Participant;

static DWORD WINAPI partner(void *context)
{
    Participant *p = context;
    LARGE_INTEGER timeout = {.QuadPart = -100000000};
    p->result = p->call(p->object, key, p->alertable, &timeout);
    return 0;
}

static BOOL partner_queued(DWORD id)
{
    enum { ThreadWaiting = 5, WaitKeyedEvent = 21 };
    ULONGLONG deadline = GetTickCount64() + 3000;
    do {
        ULONG used;
        if (NtQuerySystemInformation(SystemProcessInformation, processes, sizeof(processes), &used) != STATUS_SUCCESS)
            return FALSE;
        for (ULONG offset = 0; offset < used;) {
            SYSTEM_PROCESS_INFORMATION *process = (void *)(processes + offset);
            if ((DWORD)(ULONG_PTR)process->UniqueProcessId == GetCurrentProcessId()) {
                SYSTEM_THREAD_INFORMATION *thread = (void *)(process + 1);
                for (ULONG i = 0; i < process->NumberOfThreads; i++, thread++) {
                    if ((DWORD)(ULONG_PTR)thread->ClientId.UniqueThread == id &&
                        thread->ThreadState == ThreadWaiting && thread->WaitReason == WaitKeyedEvent)
                        return TRUE;
                }
                break;
            }
            if (!process->NextEntryOffset)
                break;
            offset += process->NextEntryOffset;
        }
        Sleep(1);
    } while (GetTickCount64() < deadline);
    return FALSE;
}

static HANDLE start_partner(Participant *p)
{
    DWORD id;
    HANDLE thread = CreateThread(nullptr, 0, partner, p, 0, &id);
    check(thread && partner_queued(id), "first participant queued before the second call");
    return thread;
}

static void finish_partner(HANDLE thread, const Participant *p, NTSTATUS expected)
{
    if (WaitForSingleObject(thread, 11000) != WAIT_OBJECT_0)
        ExitProcess(1);
    check(p->result == expected, "partner returned the expected status");
    CloseHandle(thread);
}

static void rendezvous(HANDLE object, KeyedCall first, KeyedCall second)
{
    Participant p = {.object = object, .call = first};
    HANDLE thread = start_partner(&p);
    if (!thread)
        return;
    LARGE_INTEGER poll = {};
    check(second(object, (PVOID)4, FALSE, &poll) == STATUS_TIMEOUT, "different key is isolated");
    check(second(object, key, FALSE, &poll) == STATUS_SUCCESS, "same key pairs immediately");
    finish_partner(thread, &p, STATUS_SUCCESS);
    check(second(object, key, FALSE, &poll) == STATUS_TIMEOUT, "pair consumed exactly once");
}

static void CALLBACK note_apc(ULONG_PTR context)
{
    ((Participant *)context)->apc_ran = TRUE;
}

static void alertable_wait(HANDLE object)
{
    Participant p = {.object = object, .call = wait_keyed, .alertable = TRUE};
    HANDLE thread = start_partner(&p);
    if (!thread)
        return;
    check(QueueUserAPC(note_apc, thread, (ULONG_PTR)&p) != 0, "queue an APC to the keyed waiter");
    finish_partner(thread, &p, STATUS_USER_APC);
    check(p.apc_ran, "APC ran");
    LARGE_INTEGER poll = {};
    check(release_keyed(object, key, FALSE, &poll) == STATUS_TIMEOUT, "APC removed the pending waiter");
}

static OBJECT_ATTRIBUTES named_attributes(PWSTR name, PUNICODE_STRING string)
{
    USHORT bytes = lstrlenW(name) * sizeof(WCHAR);
    *string = (UNICODE_STRING){bytes, bytes + sizeof(WCHAR), name};
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, string, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    return attributes;
}

static void child_probe(PWSTR name)
{
    UNICODE_STRING string;
    OBJECT_ATTRIBUTES attributes = named_attributes(name, &string);
    HANDLE handle;
    if (open_keyed(&handle, 2, &attributes) != STATUS_SUCCESS)
        ExitProcess(2);
    LARGE_INTEGER poll = {};
    NTSTATUS status = release_keyed(handle, key, FALSE, &poll);
    CloseHandle(handle);
    ExitProcess(status != STATUS_TIMEOUT);
}

static void named_rendezvous(void)
{
    WCHAR name[] = L"\\BaseNamedObjects\\MimeKeyedRendezvous-00000000";
    DWORD pid = GetCurrentProcessId();
    for (unsigned i = 0; i < 8; i++)
        name[sizeof(name) / sizeof(*name) - 2 - i] = L"0123456789abcdef"[(pid >> (i * 4)) & 15];

    UNICODE_STRING string;
    OBJECT_ATTRIBUTES attributes = named_attributes(name, &string);
    HANDLE original = nullptr, reopened = nullptr;
    check(create_keyed(&original, 3, &attributes, 0) == STATUS_SUCCESS, "create named keyed event");
    if (!original)
        return;
    check(open_keyed(&reopened, 2, &attributes) == STATUS_SUCCESS, "open named keyed event");
    if (reopened) {
        Participant p = {.object = original, .call = wait_keyed};
        HANDLE thread = start_partner(&p);
        if (thread) {
            WCHAR image[MAX_PATH];
            DWORD path_length = GetModuleFileNameW(nullptr, image, MAX_PATH);
            STARTUPINFOW startup = {.cb = sizeof(startup)};
            PROCESS_INFORMATION child;
            BOOL created = path_length && path_length < MAX_PATH &&
                CreateProcessW(image, name, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child);
            check(created, "launch a second process to open the same keyed event");
            if (created) {
                DWORD code;
                check(WaitForSingleObject(child.hProcess, 4000) == WAIT_OBJECT_0 &&
                      GetExitCodeProcess(child.hProcess, &code) && !code, "key is isolated across processes");
                CloseHandle(child.hThread);
                CloseHandle(child.hProcess);
            }
            check(CloseHandle(original), "close the handle used by the queued waiter");
            original = nullptr;
            LARGE_INTEGER poll = {};
            check(release_keyed(reopened, key, FALSE, &poll) == STATUS_SUCCESS, "reopened handle pairs with the in-flight wait");
            finish_partner(thread, &p, STATUS_SUCCESS);
        }
        CloseHandle(reopened);
    }
    if (original)
        CloseHandle(original);
}

void mainCRTStartup(void)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    create_keyed = (CreateKeyed)GetProcAddress(ntdll, "NtCreateKeyedEvent");
    open_keyed = (OpenKeyed)GetProcAddress(ntdll, "NtOpenKeyedEvent");
    wait_keyed = (KeyedCall)GetProcAddress(ntdll, "NtWaitForKeyedEvent");
    release_keyed = (KeyedCall)GetProcAddress(ntdll, "NtReleaseKeyedEvent");
    check(create_keyed && open_keyed && wait_keyed && release_keyed, "public keyed event entry points");
    if (create_keyed && open_keyed && wait_keyed && release_keyed) {
        PWSTR command = GetCommandLineW();
        if (*command == L'\\')
            child_probe(command);
        HANDLE object = nullptr;
        check(create_keyed(&object, 3, nullptr, 0) == STATUS_SUCCESS && object, "create private keyed event");
        if (object) {
            LARGE_INTEGER poll = {};
            check(wait_keyed(object, (PVOID)3, FALSE, &poll) == STATUS_INVALID_PARAMETER_1, "reject an odd key");
            check(wait_keyed(object, key, FALSE, (PLARGE_INTEGER)1) == STATUS_ACCESS_VIOLATION,
                  "capture a faulty timeout pointer");
            rendezvous(object, wait_keyed, release_keyed);
            rendezvous(object, release_keyed, wait_keyed);
            alertable_wait(object);
            CloseHandle(object);
        }
        rendezvous(nullptr, wait_keyed, release_keyed);
        named_rendezvous();
    }
    if (!failures)
        check(TRUE, "REGRESSION PASS keyed-event-rendezvous");
    ExitProcess(failures != 0);
}
