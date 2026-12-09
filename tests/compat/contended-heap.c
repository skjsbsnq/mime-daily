#include <mime/win32/winbase.h>

#define WORKERS 8
#define BLOCKS 128
static HANDLE heap, start;
static PVOID blocks[WORKERS][BLOCKS];
static DWORD WINAPI allocate_blocks(PVOID context)
{
    ULONG worker = (ULONG)(ULONG_PTR)context;
    WaitForSingleObject(start, INFINITE);
    for (ULONG pass = 0; pass < 10; ++pass) {
        for (ULONG i = 0; i < BLOCKS; ++i) {
            SIZE_T size = i == BLOCKS - 1 ? 600000 : (i + 1) * 9;
            UCHAR *data = HeapAlloc(heap, HEAP_ZERO_MEMORY, size);
            if (!data || data[0] || data[size - 1])
                return 1;
            data[0] = (UCHAR)(worker + 1);
            data[size - 1] = (UCHAR)i;
            if (pass == 9)
                blocks[worker][i] = data;
            else if (!HeapFree(heap, 0, data))
                return 2;
        }
    }
    return 0;
}

static DWORD WINAPI free_blocks(PVOID context)
{
    ULONG worker = (ULONG)(ULONG_PTR)context;
    for (ULONG i = 0; i < BLOCKS; ++i) {
        SIZE_T size = i == BLOCKS - 1 ? 600000 : (i + 1) * 9;
        UCHAR *data = blocks[worker][i];
        if (HeapSize(heap, 0, data) != size)
            return 3;
        data = HeapReAlloc(heap, HEAP_ZERO_MEMORY, data, size + 80);
        if (!data || data[0] != worker + 1 || data[size - 1] != i || data[size + 79] ||
            !HeapFree(heap, 0, data))
            return 4;
    }
    return 0;
}

static BOOL join(HANDLE threads[])
{
    if (WaitForMultipleObjects(WORKERS, threads, TRUE, 30000) != WAIT_OBJECT_0)
        return FALSE;
    for (ULONG i = 0; i < WORKERS; ++i) {
        DWORD code;
        if (!GetExitCodeThread(threads[i], &code) || code || !CloseHandle(threads[i]))
            return FALSE;
    }
    return TRUE;
}

static BOOL exercise(void)
{
    HANDLE threads[WORKERS];
    heap = HeapCreate(0, 0, 0);
    start = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!heap || !start)
        return FALSE;
    for (ULONG i = 0; i < WORKERS; ++i)
        if (!(threads[i] = CreateThread(nullptr, 0, allocate_blocks, (PVOID)(ULONG_PTR)i, 0, nullptr)))
            return FALSE;
    SetEvent(start);
    if (!join(threads) || !HeapLock(heap) || !HeapLock(heap))
        return FALSE;
    PROCESS_HEAP_ENTRY entry = {};
    ULONG busy = 0;
    while (HeapWalk(heap, &entry))
        if (entry.wFlags & PROCESS_HEAP_ENTRY_BUSY)
            ++busy;
    if (busy != WORKERS * BLOCKS)
        return FALSE;
    for (ULONG i = 0; i < WORKERS; ++i)
        if (!(threads[i] = CreateThread(nullptr, 0, free_blocks, (PVOID)(ULONG_PTR)i, 0, nullptr)))
            return FALSE;
    if (WaitForMultipleObjects(WORKERS, threads, FALSE, 30) != WAIT_TIMEOUT ||
        !HeapUnlock(heap) || WaitForMultipleObjects(WORKERS, threads, FALSE, 30) != WAIT_TIMEOUT ||
        !HeapUnlock(heap) || !join(threads))
        return FALSE;
    entry = (PROCESS_HEAP_ENTRY){};
    while (HeapWalk(heap, &entry))
        if (entry.wFlags & PROCESS_HEAP_ENTRY_BUSY)
            return FALSE;
    return CloseHandle(start) && HeapDestroy(heap);
}

void mainCRTStartup(void)
{
    if (GetEnvironmentVariableW(L"MIME_TEST_HEAP_CHILD", nullptr, 0))
        ExitProcess(exercise() ? 0 : 1);
    WCHAR path[MAX_PATH], command[] = L"heap-test";
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH))
        ExitProcess(2);
    PCWSTR name = path;
    for (PCWSTR p = path; *p; ++p)
        if (*p == L'\\')
            name = p + 1;
    if (!SetEnvironmentVariableW(L"MIME_TEST_HEAP_CHILD", L"1") ||
        !SetEnvironmentVariableW(L"MIME_HEAP_ARENA_IMAGE", name))
        ExitProcess(2);
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION child;
    if (!CreateProcessW(path, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child))
        ExitProcess(2);
    CloseHandle(child.hThread);
    DWORD code = 1, count;
    if (WaitForSingleObject(child.hProcess, 60000) == WAIT_OBJECT_0)
        GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hProcess);
    if (code == 0) {
        const char msg[] = "REGRESSION PASS contended-heap\n";
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), msg, sizeof(msg) - 1, &count, nullptr);
    }
    ExitProcess(code);
}
