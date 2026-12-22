#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/objbase.h>
#include <mime/win32/shellapi.h>
#include <mime/win32/shlobj.h>
#include <mime/win32/winerror.h>
#include <rtl.h>

#define RUN_SUBKEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN32_SUBKEY \
  L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run"
#define POLICIES_EXPLORER \
  L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer"
#define STARTUP_APPROVED_PREFIX \
  L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\"
#define SESSION_INFO_KEY \
  L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SessionInfo"
#define SCM_AUTOSTART_EVENT L"Global\\SC_AutoStartComplete"

typedef struct RUN_ENTRY {
  WCHAR *Name;
  WCHAR *Command;
} RUN_ENTRY;

static void *alloc_zero(SIZE_T bytes)
{
  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
}

static void free_mem(void *ptr)
{
  if (ptr)
    HeapFree(GetProcessHeap(), 0, ptr);
}

static BOOL policy_disabled(const WCHAR *value_name)
{
  static const HKEY roots[2] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
  for (SIZE_T i = 0; i < RTL_NUMBER_OF(roots); i++) {
    HKEY key;
    if (RegOpenKeyExW(roots[i], POLICIES_EXPLORER, 0,
                      KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key)) {
      continue;
    }
    DWORD val = 0;
    DWORD type = 0;
    DWORD size = sizeof(val);
    LSTATUS err = RegQueryValueExW(key, value_name, nullptr, &type,
                                   (BYTE *)&val, &size);
    RegCloseKey(key);
    if (err == ERROR_SUCCESS && type == REG_DWORD && size >= sizeof(val) &&
        val != 0) {
      return TRUE;
    }
  }
  return FALSE;
}

static BOOL claim_session_startup(void)
{
  DWORD session_id = 0;
  ProcessIdToSessionId(GetCurrentProcessId(), &session_id);

  HKEY info_key = nullptr;
  LSTATUS err = RegCreateKeyExW(
    HKEY_CURRENT_USER, SESSION_INFO_KEY, 0, nullptr, REG_OPTION_NON_VOLATILE,
    KEY_CREATE_SUB_KEY, nullptr, &info_key, nullptr);
  if (err == ERROR_SUCCESS) {
    WCHAR sess_name[32];
    _snwprintf(sess_name, RTL_NUMBER_OF(sess_name), L"%lu",
               (unsigned long)session_id);
    sess_name[RTL_NUMBER_OF(sess_name) - 1] = 0;

    HKEY sess_key = nullptr;
    err = RegCreateKeyExW(
      info_key, sess_name, 0, nullptr, REG_OPTION_VOLATILE,
      KEY_CREATE_SUB_KEY, nullptr, &sess_key, nullptr);
    RegCloseKey(info_key);
    if (err == ERROR_SUCCESS) {
      HKEY done_key = nullptr;
      DWORD disp = 0;
      err = RegCreateKeyExW(
        sess_key, L"StartupHasBeenRun", 0, nullptr, REG_OPTION_VOLATILE,
        KEY_QUERY_VALUE, nullptr, &done_key, &disp);
      RegCloseKey(sess_key);
      if (err == ERROR_SUCCESS) {
        RegCloseKey(done_key);
        return disp != REG_OPENED_EXISTING_KEY;
      }
    }
  }

  HANDLE ev = CreateEventW(nullptr, TRUE, TRUE,
                           L"Local\\ExplorerStartupHasBeenRun");
  if (!ev)
    return TRUE;
  return GetLastError() != ERROR_ALREADY_EXISTS;
}

static void wait_for_services(void)
{
  HANDLE ev = nullptr;
  for (DWORD tries = 0; tries < 300; tries++) {
    ev = OpenEventW(SYNCHRONIZE, FALSE, SCM_AUTOSTART_EVENT);
    if (ev)
      break;
    Sleep(20);
  }
  if (!ev)
    return;
  WaitForSingleObject(ev, 10000);
  CloseHandle(ev);
}

/* Windows 11 explorer.exe treats odd bit 0 of state DWORD as disabled. */
static BOOL is_approved(HKEY root, const WCHAR *category, const WCHAR *name)
{
  WCHAR subkey[160];
  _snwprintf(subkey, RTL_NUMBER_OF(subkey), L"%ls%ls",
             STARTUP_APPROVED_PREFIX, category);
  subkey[RTL_NUMBER_OF(subkey) - 1] = 0;

  HKEY key;
  if (RegOpenKeyExW(root, subkey, 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key))
    return TRUE;

  BYTE data[32];
  DWORD type = 0;
  DWORD size = sizeof(data);
  LSTATUS err = RegQueryValueExW(key, name, nullptr, &type, data, &size);
  RegCloseKey(key);
  if (err == ERROR_SUCCESS && type == REG_BINARY && size >= sizeof(DWORD)) {
    if (data[0] & 1)
      return FALSE;
  }
  return TRUE;
}

static WCHAR *expand_command(const WCHAR *raw)
{
  DWORD needed = ExpandEnvironmentStringsW(raw, nullptr, 0);
  if (!needed)
    return nullptr;
  WCHAR *out = alloc_zero(((SIZE_T)needed + 1) * sizeof(WCHAR));
  if (!out)
    return nullptr;
  DWORD written = ExpandEnvironmentStringsW(raw, out, needed);
  if (!written || written > needed) {
    free_mem(out);
    return nullptr;
  }
  return out;
}

static BOOL file_exists_regular(const WCHAR *path)
{
  DWORD attr = GetFileAttributesW(path);
  return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static BOOL split_for_shell(const WCHAR *line, WCHAR *file, SIZE_T file_cap,
                            const WCHAR **params)
{
  *params = L"";
  if (*line == L'"') {
    const WCHAR *start = line + 1;
    const WCHAR *end = wcschr(start, L'"');
    SIZE_T len = end ? (SIZE_T)(end - start) : wcslen(start);
    if (!len || len >= file_cap)
      return FALSE;
    memcpy(file, start, len * sizeof(WCHAR));
    file[len] = 0;
    const WCHAR *rest = end ? end + 1 : start + len;
    while (*rest == L' ' || *rest == L'\t')
      rest++;
    *params = rest;
    return TRUE;
  }

  SIZE_T total = wcslen(line);
  for (SIZE_T pos = 0; pos <= total; pos++) {
    if (line[pos] != 0 && line[pos] != L' ' && line[pos] != L'\t')
      continue;
    if (pos > 0 && pos < file_cap) {
      memcpy(file, line, pos * sizeof(WCHAR));
      file[pos] = 0;
      if (file_exists_regular(file)) {
        const WCHAR *rest = line + pos;
        while (*rest == L' ' || *rest == L'\t')
          rest++;
        *params = rest;
        return TRUE;
      }
    }
  }

  SIZE_T first = 0;
  while (line[first] && line[first] != L' ' && line[first] != L'\t')
    first++;
  if (!first || first >= file_cap)
    return FALSE;
  memcpy(file, line, first * sizeof(WCHAR));
  file[first] = 0;
  const WCHAR *rest = line + first;
  while (*rest == L' ' || *rest == L'\t')
    rest++;
  *params = rest;
  return TRUE;
}

static void launch_command(const WCHAR *raw)
{
  WCHAR *expanded = expand_command(raw);
  if (!expanded)
    return;

  const WCHAR *trimmed = expanded;
  while (*trimmed == L' ' || *trimmed == L'\t')
    trimmed++;
  if (!*trimmed) {
    free_mem(expanded);
    return;
  }

  SIZE_T len = wcslen(trimmed);
  WCHAR *writable = alloc_zero((len + 1) * sizeof(WCHAR));
  if (writable) {
    memcpy(writable, trimmed, (len + 1) * sizeof(WCHAR));
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    BOOL ok = CreateProcessW(
      nullptr, writable, nullptr, nullptr, FALSE, 0, nullptr, nullptr,
      &si, &pi);
    DWORD err = ok ? ERROR_SUCCESS : GetLastError();
    free_mem(writable);
    if (ok) {
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
      free_mem(expanded);
      return;
    }
    if (err == ERROR_ELEVATION_REQUIRED) {
      free_mem(expanded);
      return;
    }
  }

  WCHAR file[MAX_PATH];
  const WCHAR *params = L"";
  if (split_for_shell(trimmed, file, RTL_NUMBER_OF(file), &params)) {
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = file;
    sei.lpParameters = params[0] ? params : nullptr;
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
  }
  free_mem(expanded);
}

static void run_registry_key(HKEY root, const WCHAR *subkey, REGSAM view,
                             const WCHAR *approval_category)
{
  HKEY key;
  if (RegOpenKeyExW(root, subkey, 0, KEY_QUERY_VALUE | view, &key))
    return;

  DWORD value_count = 0;
  DWORD max_name = 0;
  DWORD max_data = 0;
  if (RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr,
                       nullptr, &value_count, &max_name, &max_data,
                       nullptr, nullptr) != ERROR_SUCCESS ||
      value_count == 0) {
    RegCloseKey(key);
    return;
  }

  DWORD name_cap = max_name + 2;
  DWORD data_cap = max_data + sizeof(WCHAR) * 2;
  WCHAR *name_buf = alloc_zero((SIZE_T)name_cap * sizeof(WCHAR));
  BYTE *data_buf = alloc_zero(data_cap);
  RUN_ENTRY *entries = alloc_zero((SIZE_T)value_count * sizeof(*entries));
  DWORD count = 0;

  if (name_buf && data_buf && entries) {
    for (DWORD i = 0; i < value_count; i++) {
      DWORD name_len = name_cap;
      DWORD type = 0;
      DWORD data_len = data_cap - (DWORD)(sizeof(WCHAR) * 2);
      LSTATUS err = RegEnumValueW(
        key, i, name_buf, &name_len, nullptr, &type, data_buf, &data_len);
      if (err == ERROR_NO_MORE_ITEMS)
        break;
      if (err != ERROR_SUCCESS || !name_len)
        continue;
      if (type != REG_SZ && type != REG_EXPAND_SZ)
        continue;
      if (data_len < sizeof(WCHAR))
        continue;

      WCHAR *cmd = (WCHAR *)data_buf;
      cmd[data_len / sizeof(WCHAR)] = 0;
      if (!cmd[0])
        continue;

      WCHAR *name_copy = alloc_zero(((SIZE_T)name_len + 1) * sizeof(WCHAR));
      SIZE_T cmd_chars = wcslen(cmd);
      WCHAR *cmd_copy = alloc_zero((cmd_chars + 1) * sizeof(WCHAR));
      if (!name_copy || !cmd_copy) {
        free_mem(name_copy);
        free_mem(cmd_copy);
        continue;
      }
      memcpy(name_copy, name_buf, ((SIZE_T)name_len + 1) * sizeof(WCHAR));
      memcpy(cmd_copy, cmd, (cmd_chars + 1) * sizeof(WCHAR));
      entries[count].Name = name_copy;
      entries[count].Command = cmd_copy;
      count++;
    }
  }

  RegCloseKey(key);
  free_mem(name_buf);
  free_mem(data_buf);

  for (DWORD i = 0; i < count; i++) {
    if (is_approved(root, approval_category, entries[i].Name))
      launch_command(entries[i].Command);
    free_mem(entries[i].Name);
    free_mem(entries[i].Command);
  }
  free_mem(entries);
}

static void run_startup_folder(const GUID *folder_id, HKEY approval_root)
{
  PWSTR dir = nullptr;
  if (FAILED(SHGetKnownFolderPath(folder_id, 0, nullptr, &dir)) || !dir)
    return;

  SIZE_T dir_len = wcslen(dir);
  if (!dir_len || dir_len + 4 >= MAX_PATH) {
    CoTaskMemFree(dir);
    return;
  }

  WCHAR pattern[MAX_PATH];
  _snwprintf(pattern, RTL_NUMBER_OF(pattern), L"%ls\\*", dir);
  pattern[RTL_NUMBER_OF(pattern) - 1] = 0;

  WIN32_FIND_DATAW fd;
  HANDLE find = FindFirstFileW(pattern, &fd);
  if (find == INVALID_HANDLE_VALUE) {
    CoTaskMemFree(dir);
    return;
  }

  do {
    if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
      continue;
    if (fd.dwFileAttributes &
        (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN |
         FILE_ATTRIBUTE_SYSTEM)) {
      continue;
    }
    if (!_wcsicmp(fd.cFileName, L"desktop.ini"))
      continue;
    if (!is_approved(approval_root, L"StartupFolder", fd.cFileName))
      continue;

    SIZE_T name_len = wcslen(fd.cFileName);
    if (dir_len + 1 + name_len >= MAX_PATH)
      continue;

    WCHAR full[MAX_PATH];
    _snwprintf(full, RTL_NUMBER_OF(full), L"%ls\\%ls", dir, fd.cFileName);
    full[RTL_NUMBER_OF(full) - 1] = 0;

    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = full;
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
  } while (FindNextFileW(find, &fd));

  FindClose(find);
  CoTaskMemFree(dir);
}

void ShellRunStartupSync(HWND tray_window)
{
  if (tray_window)
    SendMessageW(tray_window, WM_NULL, 0, 0);

  wait_for_services();

  if (!claim_session_startup())
    return;

  HRESULT hr = CoInitializeEx(
    nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

  if (!policy_disabled(L"DisableLocalMachineRun")) {
    run_registry_key(HKEY_LOCAL_MACHINE, RUN_SUBKEY, KEY_WOW64_64KEY, L"Run");
    run_registry_key(HKEY_LOCAL_MACHINE, RUN_SUBKEY, KEY_WOW64_32KEY, L"Run32");
  }
  if (!policy_disabled(L"DisableCurrentUserRun")) {
    run_registry_key(HKEY_CURRENT_USER, RUN_SUBKEY, KEY_WOW64_64KEY, L"Run");
    run_registry_key(HKEY_CURRENT_USER, RUN32_SUBKEY, KEY_WOW64_64KEY,
                     L"Run32");
  }

  run_startup_folder(&FOLDERID_CommonStartup, HKEY_LOCAL_MACHINE);
  run_startup_folder(&FOLDERID_Startup, HKEY_CURRENT_USER);

  if (SUCCEEDED(hr))
    CoUninitialize();
}

static DWORD WINAPI startup_thread(void *param)
{
  ShellRunStartupSync((HWND)param);
  return 0;
}

void ShellStartStartup(HWND tray_window)
{
  HANDLE thread = CreateThread(
    nullptr, 0, startup_thread, tray_window, 0, nullptr);
  if (thread)
    CloseHandle(thread);
}
