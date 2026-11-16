/* Independent COM/UI regression; no production implementation is linked here.
 * Build/run contract and limits: folder-selection.md. All window messages are
 * confined to this process. No SendInput, global hooks, or application windows. */
#include <mime/win32/ole2.h>
#include <mime/win32/shobjidl.h>
#include <mime/win32/commctrl.h>
#include <mime/win32/winnls.h>

#define IDC_BACK 1001
#define IDC_UP 1002
#define IDC_TREE 1005
#define IDC_LIST 1006
#define IDC_NAME 1008
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define CASE_MS 5000
#define HARD_MS 75000

/* Freestanding PE: compiler-generated aggregate initialization needs memset. */
#undef memset
void *memset(void *p, int value, size_t n)
{
    volatile unsigned char *q = p;
    while (n--) *q++ = (unsigned char)value;
    return p;
}

static const WCHAR chinese[] = L"\x4e2d\x6587\x76ee\x5f55";
static const WCHAR *const dirs[] = {
    L"English", chinese, L"repeat", L"repeat\\repeat", L"English\\leaf", L"manual"
};
enum { ENGLISH, CHINESE, SAME_NAME, BACK, UP, TREE, CLEAR, RELATIVE, ABSOLUTE,
       INITIAL, SAVE_INITIAL, SAVE_SELECTED };
static const char *const labels[] = {
    "double-English", "double-Chinese", "same-name-child", "back", "up", "tree-parent",
    "clear-selection", "typed-relative-same-text", "typed-absolute", "initial-SetFileName",
    "save-initial-across-folder", "save-selected-across-folder"
};
static WCHAR root[MAX_PATH], start[MAX_PATH], shown[MAX_PATH], expected[MAX_PATH];
static DWORD pid;
static IFileDialog *dialog;
static IOleWindow *ole_window;
static HWND window, list, name_edit;
static UINT case_id, phase, failures;
static BOOL busy, acted;
static const char *problem;
static volatile LONG case_deadline, timed_out;
static DWORD hard_start;
static HANDLE finished;
static UINT created_dirs;
static BOOL created_root, created_file;

static void out(const char *s)
{
    DWORD n = 0, written;
    while (s[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &written, nullptr);
}
static void wide_out(LPCWSTR text)
{
    char utf8[MAX_PATH * 4];
    if (text && WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof(utf8), nullptr, nullptr))
        out(utf8);
    else out("<none>");
}
static BOOL equal(LPCWSTR a, LPCWSTR b)
{
    if (!a || !b) return FALSE;
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static void path(WCHAR *dest, LPCWSTR relative)
{
    lstrcpyW(dest, root);
    if (relative && *relative) { lstrcatW(dest, L"\\"); lstrcatW(dest, relative); }
}
static BOOL own(HWND h)
{
    DWORD owner = 0;
    return h && GetWindowThreadProcessId(h, &owner) && owner == pid;
}
static LRESULT send(HWND h, UINT msg, WPARAM w, LPARAM l)
{
    if (!own(h)) { problem = "missing/non-owned control"; return 0; }
    return SendMessageW(h, msg, w, l);
}
static BOOL CALLBACK close_own(HWND h, LPARAM ignored)
{
    (void)ignored;
    if (own(h)) PostMessageW(h, WM_CLOSE, 0, 0);
    return TRUE;
}
static BOOL WINAPI console_event(DWORD event)
{
    (void)event;
    /* A run-connection control event targets this console, not other programs. */
    TerminateProcess(GetCurrentProcess(), 124);
    return TRUE;
}
static DWORD WINAPI watchdog(void *unused)
{
    (void)unused;
    while (WaitForSingleObject(finished, 50) == WAIT_TIMEOUT) {
        DWORD now = GetTickCount();
        LONG deadline = InterlockedCompareExchange(&case_deadline, 0, 0);
        if (now - hard_start >= HARD_MS)
            TerminateProcess(GetCurrentProcess(), 124);
        if (deadline && (LONG)(now - (DWORD)deadline) >= 0) {
            InterlockedExchange(&timed_out, 1);
            EnumWindows(close_own, 0); /* includes our nested warning box */
            if ((LONG)(now - (DWORD)deadline) >= 1500 &&
                deadline == InterlockedCompareExchange(&case_deadline, 0, 0))
                TerminateProcess(GetCurrentProcess(), 124);
        }
    }
    return 0;
}
static BOOL current_folder(LPCWSTR wanted)
{
    IShellItem *item = nullptr;
    LPWSTR text = nullptr;
    HRESULT hr = dialog->lpVtbl->GetFolder(dialog, &item);
    if (SUCCEEDED(hr) && item) hr = item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &text);
    BOOL ok = SUCCEEDED(hr) && equal(text, wanted);
    if (!ok) { out("  current="); wide_out(text); out(" wanted="); wide_out(wanted); out("\n"); }
    CoTaskMemFree(text);
    if (item) item->lpVtbl->Release(item);
    return ok;
}
static int select_row(LPCWSTR label)
{
    int count = (int)send(list, LVM_GETITEMCOUNT, 0, 0);
    if (count < 0 || count > 4096) return -1;
    for (int row = 0; row < count; row++) {
        WCHAR text[MAX_PATH];
        LVITEMW item = {.iSubItem = 0, .pszText = text, .cchTextMax = MAX_PATH};
        text[0] = 0;
        send(list, LVM_GETITEMTEXTW, row, (LPARAM)&item);
        if (!equal(text, label)) continue;
        LVITEMW state = {.stateMask = LVIS_SELECTED | LVIS_FOCUSED};
        send(list, LVM_SETITEMSTATE, (WPARAM)-1, (LPARAM)&state);
        state.state = LVIS_SELECTED | LVIS_FOCUSED;
        send(list, LVM_SETITEMSTATE, row, (LPARAM)&state);
        if (send(list, LVM_GETSELECTEDCOUNT, 0, 0) != 1 ||
            !(send(list, LVM_GETITEMSTATE, row, LVIS_SELECTED) & LVIS_SELECTED)) return -1;
        return row;
    }
    return -1;
}
static void double_row(int row)
{
    /* Real selected list row + the notification produced by a double click.
     * No implementation entrypoint/private object or host pointer is used. */
    NMITEMACTIVATE activation = {.hdr = {.hwndFrom = list, .idFrom = IDC_LIST, .code = NM_DBLCLK},
                                 .iItem = row, .iSubItem = 0};
    send(window, WM_NOTIFY, IDC_LIST, (LPARAM)&activation);
}
static BOOL enter(LPCWSTR label)
{
    int row = select_row(label);
    if (row < 0) return FALSE;
    double_row(row);
    return !problem;
}
static void edit(LPCWSTR text)
{
    /* WM_SETTEXT gives the edit its normal EN_CHANGE, including identical text.
     * It is deliberately not IFileDialog::SetFileName (tested separately). */
    send(name_edit, WM_SETTEXT, 0, (LPARAM)text);
}
static BOOL name_is(LPCWSTR wanted)
{
    WCHAR text[MAX_PATH];
    text[0] = 0;
    send(name_edit, WM_GETTEXT, MAX_PATH, (LPARAM)text);
    if (equal(text, wanted)) return TRUE;
    out("  NameEdit="); wide_out(text); out(" wanted="); wide_out(wanted); out("\n");
    return FALSE;
}
static void cancel(const char *reason)
{
    if (!problem) problem = reason;
    dialog->lpVtbl->Close(dialog, HRESULT_FROM_WIN32(ERROR_CANCELLED));
}
static void act(void)
{
    if (!window) {
        HWND found = nullptr;
        if (FAILED(ole_window->lpVtbl->GetWindow(ole_window, &found)) || !found) return;
        if (!own(found)) { cancel("non-owned COM window"); return; }
        window = found;
        list = GetDlgItem(window, IDC_LIST);
        name_edit = GetDlgItem(window, IDC_NAME);
        if (!own(list) || !own(name_edit)) { cancel("Mime control IDs unavailable"); return; }
    }
    if (!phase) {
        if (!current_folder(start)) { cancel("initial folder mismatch"); return; }
        phase = 1;
        switch (case_id) {
        case ENGLISH: case BACK: case TREE: case SAVE_INITIAL:
            if (!enter(L"English")) cancel("English row unavailable");
            break;
        case CHINESE:
            if (!enter(chinese)) cancel("Chinese row unavailable");
            break;
        case SAME_NAME:
            if (!enter(L"repeat")) cancel("repeat row unavailable");
            break;
        case UP:
            if (select_row(L"leaf") < 0) { cancel("leaf row unavailable"); break; }
            send(GetDlgItem(window, IDC_UP), BM_CLICK, 0, 0);
            break;
        case CLEAR: {
            if (select_row(L"English") < 0) { cancel("English row unavailable"); break; }
            LVITEMW state = {.stateMask = LVIS_SELECTED | LVIS_FOCUSED};
            send(list, LVM_SETITEMSTATE, (WPARAM)-1, (LPARAM)&state);
            if (send(list, LVM_GETSELECTEDCOUNT, 0, 0)) cancel("selection not cleared");
            break;
        }
        case RELATIVE: case ABSOLUTE: {
            int row = select_row(case_id == RELATIVE ? L"repeat" : L"English");
            if (row < 0) { cancel("typed-path row unavailable"); break; }
            WCHAR absolute[MAX_PATH];
            path(absolute, L"manual");
            edit(case_id == RELATIVE ? L"repeat" : absolute);
            double_row(row);
            break;
        }
        case INITIAL:
            if (!name_is(L"manual")) cancel("initial SetFileName lost");
            break;
        case SAVE_SELECTED:
            if (select_row(L"draft.txt") < 0 || !name_is(L"draft.txt")) {
                cancel("Save file selection did not populate name"); break;
            }
            if (!enter(L"English")) cancel("Save English row unavailable");
            break;
        }
        return;
    }
    if (phase == 1 && (case_id == BACK || case_id == TREE)) {
        WCHAR english[MAX_PATH];
        path(english, L"English");
        if (!current_folder(english) || select_row(L"leaf") < 0) {
            cancel("navigation precondition failed"); return;
        }
        phase = 2;
        if (case_id == BACK) send(GetDlgItem(window, IDC_BACK), BM_CLICK, 0, 0);
        else {
            HWND tree = GetDlgItem(window, IDC_TREE);
            HTREEITEM caret = (HTREEITEM)send(tree, TVM_GETNEXTITEM, TVGN_CARET, 0);
            HTREEITEM parent = caret ? (HTREEITEM)send(tree, TVM_GETNEXTITEM, TVGN_PARENT, (LPARAM)caret) : nullptr;
            if (!parent || !send(tree, TVM_SELECTITEM, TVGN_CARET, (LPARAM)parent))
                cancel("tree parent unavailable (not silently skipped)");
        }
        return;
    }
    if (!current_folder(shown)) { cancel("navigation did not reach expected folder"); return; }
    LPCWSTR wanted = case_id == RELATIVE ? L"repeat" : case_id == INITIAL ? L"manual" :
                     case_id == SAVE_INITIAL ? L"keep.txt" : case_id == SAVE_SELECTED ? L"draft.txt" : L"";
    WCHAR absolute[MAX_PATH];
    if (case_id == ABSOLUTE) { path(absolute, L"manual"); wanted = absolute; }
    if (!name_is(wanted) && !problem) problem = "name provenance not preserved/cleared";
    acted = TRUE;
    phase = 3;
    /* Avoid on_ok's special address/tree focus branches; no global activation. */
    if (own(name_edit)) SetFocus(name_edit);
    send(window, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)GetDlgItem(window, IDOK));
}
static void CALLBACK tick(HWND h, UINT msg, UINT_PTR id, DWORD time)
{
    (void)h; (void)msg; (void)id; (void)time;
    if (busy || acted || !dialog) return;
    busy = TRUE;
    act();
    busy = FALSE;
}
static void run_case(UINT n)
{
    case_id = n;
    phase = 0; busy = FALSE; acted = FALSE; problem = nullptr;
    window = list = name_edit = nullptr;
    dialog = nullptr; ole_window = nullptr;
    InterlockedExchange(&timed_out, 0);
    InterlockedExchange(&case_deadline, (LONG)(GetTickCount() + CASE_MS));
    out("CASE "); out(labels[n]); out("\n");
    path(start, n == UP ? L"English" : L"");
    LPCWSTR target = n == CHINESE ? chinese : n == SAME_NAME || n == RELATIVE ? L"repeat" :
                      n == ENGLISH || n == ABSOLUTE || n >= SAVE_INITIAL ? L"English" : L"";
    path(shown, target);
    path(expected, n == RELATIVE ? L"repeat\\repeat" : n == ABSOLUTE || n == INITIAL ? L"manual" :
                   n == SAVE_INITIAL ? L"English\\keep.txt" : n == SAVE_SELECTED ? L"English\\draft.txt" : target);
    HRESULT hr;
    if (n >= SAVE_INITIAL) {
        IFileSaveDialog *save = nullptr;
        hr = CoCreateInstance(&CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                              &IID_IFileSaveDialog, (void **)&save);
        dialog = (IFileDialog *)save;
    } else {
        IFileOpenDialog *open = nullptr;
        hr = CoCreateInstance(&CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                              &IID_IFileOpenDialog, (void **)&open);
        dialog = (IFileDialog *)open;
    }
    IShellItem *folder = nullptr, *result = nullptr;
    LPWSTR actual = nullptr;
    UINT_PTR timer = 0;
    if (FAILED(hr) || !dialog) { problem = "CoCreateInstance"; goto done; }
    hr = dialog->lpVtbl->QueryInterface(dialog, &IID_IOleWindow, (void **)&ole_window);
    if (FAILED(hr) || !ole_window) { problem = "IOleWindow"; goto done; }
    FILEOPENDIALOGOPTIONS options = FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR | FOS_DONTADDTORECENT;
    if (n < SAVE_INITIAL) options |= FOS_PICKFOLDERS | FOS_FILEMUSTEXIST;
    hr = dialog->lpVtbl->SetOptions(dialog, options);
    if (FAILED(hr)) { problem = "SetOptions"; goto done; }
    hr = SHCreateItemFromParsingName(start, nullptr, &IID_IShellItem, (void **)&folder);
    if (FAILED(hr) || !folder) { problem = "create initial shell item"; goto done; }
    hr = dialog->lpVtbl->SetFolder(dialog, folder);
    if (FAILED(hr)) { problem = "SetFolder"; goto done; }
    hr = dialog->lpVtbl->SetTitle(dialog, L"Mime folder-selection regression (self-closing)");
    if (FAILED(hr)) { problem = "SetTitle"; goto done; }
    if (n == INITIAL || n == SAVE_INITIAL) {
        hr = dialog->lpVtbl->SetFileName(dialog, n == INITIAL ? L"manual" : L"keep.txt");
        if (FAILED(hr)) { problem = "SetFileName"; goto done; }
    }
    timer = SetTimer(nullptr, 0, 40, tick);
    if (!timer) { problem = "SetTimer"; goto done; }
    hr = dialog->lpVtbl->Show(dialog, nullptr);
    KillTimer(nullptr, timer); timer = 0;
    if (hr == S_OK) {
        hr = dialog->lpVtbl->GetResult(dialog, &result);
        if (hr == S_OK && result) hr = result->lpVtbl->GetDisplayName(result, SIGDN_FILESYSPATH, &actual);
    }
    if (InterlockedCompareExchange(&timed_out, 0, 0)) problem = "dialog timeout (self-closed)";
    if (!acted && !problem) problem = "automation never reached accept";
    if ((hr != S_OK || !equal(actual, expected)) && !problem) problem = "exact result mismatch";
done:
    if (timer) KillTimer(nullptr, timer);
    out(problem ? "FAIL " : "PASS "); out(labels[n]);
    if (problem) { failures++; out(" -- "); out(problem); }
    out("\n  expected="); wide_out(expected); out("\n  actual="); wide_out(actual);
    char hex[40]; wsprintfA(hex, "\n  HRESULT=0x%08lx\n", (unsigned long)hr); out(hex);
    CoTaskMemFree(actual);
    if (result) result->lpVtbl->Release(result);
    if (folder) folder->lpVtbl->Release(folder);
    if (ole_window) ole_window->lpVtbl->Release(ole_window);
    if (dialog) dialog->lpVtbl->Release(dialog);
    dialog = nullptr;
    InterlockedExchange(&case_deadline, 0);
}
static BOOL fixtures(void)
{
    DWORD length = GetModuleFileNameW(nullptr, root, MAX_PATH);
    if (!length || length >= MAX_PATH) return FALSE;
    while (length && root[length - 1] != L'\\') length--;
    if (!length || length > MAX_PATH - 90) return FALSE;
    wsprintfW(root + length, L"folder-fixture-%lu-%lu", pid, GetTickCount());
    if (!CreateDirectoryW(root, nullptr)) return FALSE; /* never reuse someone else's directory */
    created_root = TRUE;
    WCHAR child[MAX_PATH];
    for (UINT i = 0; i < COUNT(dirs); i++) {
        path(child, dirs[i]);
        if (!CreateDirectoryW(child, nullptr)) return FALSE;
        created_dirs++;
    }
    path(child, L"draft.txt");
    HANDLE file = CreateFileW(child, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle(file); created_file = TRUE;
    out("FIXTURE "); wide_out(root); out("\n");
    return TRUE;
}
static BOOL cleanup(void)
{
    WCHAR child[MAX_PATH];
    BOOL ok = TRUE;
    if (created_file) { path(child, L"draft.txt"); if (!DeleteFileW(child)) ok = FALSE; }
    while (created_dirs) { path(child, dirs[--created_dirs]); if (!RemoveDirectoryW(child)) ok = FALSE; }
    if (created_root && !RemoveDirectoryW(root)) ok = FALSE;
    return ok;
}
void mainCRTStartup(void)
{
    pid = GetCurrentProcessId(); hard_start = GetTickCount();
    finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!finished || !SetConsoleCtrlHandler(console_event, TRUE)) ExitProcess(2);
    HANDLE guard = CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr);
    if (!guard) ExitProcess(2);
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) || !fixtures()) {
        out("FAIL COM/fixture setup\n"); failures++;
    } else for (UINT i = 0; i < COUNT(labels); i++) run_case(i);
    if (!cleanup()) { out("FAIL fixture cleanup\n"); failures++; }
    if (SUCCEEDED(hr)) CoUninitialize();
    SetEvent(finished);
    WaitForSingleObject(guard, 1000);
    CloseHandle(guard); CloseHandle(finished);
    out(failures ? "REGRESSION FAIL folder-selection\n" : "REGRESSION PASS folder-selection 12/12\n");
    ExitProcess(failures ? 1 : 0);
}
