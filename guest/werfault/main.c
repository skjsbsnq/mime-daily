#include <mime/ntapi.h>
#include <mime/win32/winbase.h>

NTSYSAPI NTSTATUS NTAPI RtlOpenCurrentUser(ACCESS_MASK access, PHANDLE key);

#define SHARED_SIZE 0xF8u
#define SHARED_PROCESS 0x04u
#define SHARED_THREAD 0x08u
#define SHARED_EXCEPTION_RECORD 0x10u
#define SHARED_EXC_PTRS 0xA8u
#define SHARED_RESULT 0xB0u
#define SHARED_FLAGS 0xECu
#define SHARED_FLAG_KERNEL_CRASH 0x80000000u
#define E_INVALIDARG_ 0x80070057u

#define KEY_VALUE_PARTIAL_INFO_ 2u
#define ERROR_FILE_EXISTS_ 80u
#define ERROR_ALREADY_EXISTS_ 183u
#define FILE_ATTR_DIRECTORY_ 0x10u

#define WER_DUMP_FOLDER_MAX 512u
#define WER_PATH_MAX 768u
#define WER_NAME_MAX 260u

#define WER_MINIDUMP_MINI 0x00000121u
#define WER_MINIDUMP_FULL 0x00001826u
#define WER_MINIDUMP_FULL_MASK 0x00000002u
#define WER_MINIDUMP_IGNORE_INACCESSIBLE 0x00020000u

static const WCHAR LOCAL_DUMPS_KEY[] =
  L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows\\"
  L"Windows Error Reporting\\LocalDumps";

static const WCHAR DEFAULT_DUMP_FOLDER[] = L"%LOCALAPPDATA%\\CrashDumps";

typedef struct WER_KEY_VALUE_PARTIAL {
  ULONG TitleIndex;
  ULONG Type;
  ULONG DataLength;
  UCHAR Data[1];
} WER_KEY_VALUE_PARTIAL;

typedef struct WER_EXCEPTION_RECORD64 {
  DWORD ExceptionCode;
  DWORD ExceptionFlags;
  ULONG64 ExceptionRecord;
  ULONG64 ExceptionAddress;
  DWORD NumberParameters;
  DWORD Pad;
  ULONG64 ExceptionInformation[15];
} WER_EXCEPTION_RECORD64;

#pragma pack(push, 4)
typedef struct WER_MINIDUMP_EXCEPTION_INFO {
  DWORD ThreadId;
  PVOID ExceptionPointers;
  BOOL ClientPointers;
} WER_MINIDUMP_EXCEPTION_INFO;
#pragma pack(pop)

typedef BOOL(WINAPI *MINIDUMP_WRITE_FN)(HANDLE process, DWORD pid, HANDLE file,
                                        DWORD type,
                                        WER_MINIDUMP_EXCEPTION_INFO *exc,
                                        PVOID user_streams, PVOID callback);

typedef struct WER_ARGS {
  BOOL UserCrash;
  ULONG Pid;
  ULONG Tid;
  HANDLE Shared;
} WER_ARGS;

typedef struct WER_DUMP_SETTINGS {
  WCHAR Folder[WER_DUMP_FOLDER_MAX];
  ULONG Count;
  ULONG Type;
  ULONG CustomFlags;
} WER_DUMP_SETTINGS;

static SIZE_T str_len(const WCHAR *s)
{
  SIZE_T n = 0;
  while (s && s[n])
    n++;
  return n;
}

static void init_ustr(UNICODE_STRING *u, const WCHAR *s)
{
  SIZE_T n = str_len(s);
  u->Length = (USHORT)(n * sizeof(WCHAR));
  u->MaximumLength = (USHORT)((n + 1) * sizeof(WCHAR));
  u->Buffer = (PWSTR)s;
}

static BOOL append_str(WCHAR *dst, SIZE_T cap, SIZE_T *pos, const WCHAR *src)
{
  SIZE_T p = *pos;
  while (*src) {
    if (p + 1 >= cap)
      return FALSE;
    dst[p++] = *src++;
  }
  dst[p] = 0;
  *pos = p;
  return TRUE;
}

static BOOL append_u32(WCHAR *dst, SIZE_T cap, SIZE_T *pos, ULONG val)
{
  WCHAR tmp[16];
  SIZE_T n = 0;
  do {
    tmp[n++] = (WCHAR)(L'0' + (val % 10u));
    val /= 10u;
  } while (val);
  SIZE_T p = *pos;
  if (p + n >= cap)
    return FALSE;
  while (n)
    dst[p++] = tmp[--n];
  dst[p] = 0;
  *pos = p;
  return TRUE;
}

static WCHAR fold_ascii(WCHAR c)
{
  if (c >= L'A' && c <= L'Z')
    return (WCHAR)(c + 32);
  return c;
}

static BOOL starts_with_ci(const WCHAR *s, const WCHAR *prefix)
{
  while (*prefix) {
    if (fold_ascii(*s++) != fold_ascii(*prefix++))
      return FALSE;
  }
  return TRUE;
}

static const WCHAR *skip_spaces(const WCHAR *p)
{
  while (*p == L' ' || *p == L'\t')
    p++;
  return p;
}

static const WCHAR *parse_u64(const WCHAR *p, ULONG64 *out)
{
  p = skip_spaces(p);
  ULONG64 val = 0;
  if (p[0] == L'0' && (p[1] == L'x' || p[1] == L'X')) {
    p += 2;
    while (*p) {
      ULONG digit;
      if (*p >= L'0' && *p <= L'9')
        digit = (ULONG)(*p - L'0');
      else if (*p >= L'a' && *p <= L'f')
        digit = (ULONG)(*p - L'a' + 10);
      else if (*p >= L'A' && *p <= L'F')
        digit = (ULONG)(*p - L'A' + 10);
      else
        break;
      val = (val << 4) | digit;
      p++;
    }
  }
  else {
    while (*p >= L'0' && *p <= L'9') {
      val = val * 10u + (ULONG64)(*p - L'0');
      p++;
    }
  }
  *out = val;
  return p;
}

static void parse_args(const WCHAR *line, WER_ARGS *args)
{
  memset(args, 0, sizeof(*args));
  if (!line)
    return;
  const WCHAR *p = skip_spaces(line);
  if (*p == L'"') {
    p++;
    while (*p && *p != L'"')
      p++;
    if (*p == L'"')
      p++;
  }
  else {
    while (*p && *p != L' ' && *p != L'\t')
      p++;
  }
  while (*p) {
    p = skip_spaces(p);
    if (!*p)
      break;
    if ((p[0] == L'-' || p[0] == L'/') && p[1] &&
        (p[2] == 0 || p[2] == L' ' || p[2] == L'\t')) {
      WCHAR opt = fold_ascii(p[1]);
      p += 2;
      if (opt == L'u') {
        args->UserCrash = TRUE;
      }
      else if (opt == L'p' || opt == L's' || opt == L't') {
        ULONG64 val = 0;
        p = parse_u64(p, &val);
        if (opt == L'p')
          args->Pid = (ULONG)val;
        else if (opt == L's')
          args->Shared = (HANDLE)(ULONG_PTR)val;
        else
          args->Tid = (ULONG)val;
      }
      continue;
    }
    while (*p && *p != L' ' && *p != L'\t')
      p++;
  }
}

static HANDLE open_reg_key(HANDLE root, const WCHAR *name)
{
  UNICODE_STRING u;
  init_ustr(&u, name);
  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE, root, nullptr);
  HANDLE key = nullptr;
  if (!NT_SUCCESS(NtOpenKey(&key, KEY_QUERY_VALUE, &oa)))
    return nullptr;
  return key;
}

static BOOL read_reg_dword(HANDLE key, const WCHAR *name, ULONG *out)
{
  UNICODE_STRING u;
  init_ustr(&u, name);
  UCHAR buf[sizeof(WER_KEY_VALUE_PARTIAL) + 16];
  ULONG ret = 0;
  NTSTATUS st = NtQueryValueKey(key, &u, KEY_VALUE_PARTIAL_INFO_, buf,
                                sizeof(buf), &ret);
  if (!NT_SUCCESS(st))
    return FALSE;
  const WER_KEY_VALUE_PARTIAL *info = (const WER_KEY_VALUE_PARTIAL *)buf;
  if (info->Type != REG_DWORD || info->DataLength < sizeof(ULONG))
    return FALSE;
  memcpy(out, info->Data, sizeof(ULONG));
  return TRUE;
}

static BOOL read_reg_string(HANDLE key, const WCHAR *name, WCHAR *out,
                            SIZE_T cap)
{
  UNICODE_STRING u;
  init_ustr(&u, name);
  UCHAR buf[sizeof(WER_KEY_VALUE_PARTIAL) +
            WER_DUMP_FOLDER_MAX * sizeof(WCHAR)];
  ULONG ret = 0;
  NTSTATUS st = NtQueryValueKey(key, &u, KEY_VALUE_PARTIAL_INFO_, buf,
                                sizeof(buf), &ret);
  if (!NT_SUCCESS(st))
    return FALSE;
  const WER_KEY_VALUE_PARTIAL *info = (const WER_KEY_VALUE_PARTIAL *)buf;
  if ((info->Type != REG_SZ && info->Type != REG_EXPAND_SZ) ||
      info->DataLength < sizeof(WCHAR))
    return FALSE;
  SIZE_T chars = info->DataLength / sizeof(WCHAR);
  const WCHAR *src = (const WCHAR *)info->Data;
  while (chars && src[chars - 1] == 0)
    chars--;
  if (!chars || chars >= cap)
    return FALSE;
  memcpy(out, src, chars * sizeof(WCHAR));
  out[chars] = 0;
  return TRUE;
}

static void read_settings_from_key(HANDLE key, WER_DUMP_SETTINGS *cfg)
{
  WCHAR folder[WER_DUMP_FOLDER_MAX];
  if (read_reg_string(key, L"DumpFolder", folder, WER_DUMP_FOLDER_MAX)) {
    SIZE_T pos = 0;
    append_str(cfg->Folder, WER_DUMP_FOLDER_MAX, &pos, folder);
  }
  read_reg_dword(key, L"DumpCount", &cfg->Count);
  read_reg_dword(key, L"DumpType", &cfg->Type);
  read_reg_dword(key, L"CustomDumpFlags", &cfg->CustomFlags);
}

static BOOL resolve_hkcu_local_appdata(WCHAR *out, SIZE_T cap)
{
  HANDLE hkcu = nullptr;
  if (!NT_SUCCESS(RtlOpenCurrentUser(KEY_QUERY_VALUE, &hkcu)) || !hkcu)
    return FALSE;
  BOOL ok = FALSE;
  HANDLE ve = open_reg_key(hkcu, L"Volatile Environment");
  if (ve) {
    if (read_reg_string(ve, L"LOCALAPPDATA", out, cap)) {
      ok = TRUE;
    }
    else {
      WCHAR prof[WER_DUMP_FOLDER_MAX];
      if (read_reg_string(ve, L"USERPROFILE", prof, WER_DUMP_FOLDER_MAX)) {
        SIZE_T pos = 0;
        ok = append_str(out, cap, &pos, prof) &&
             append_str(out, cap, &pos, L"\\AppData\\Local");
      }
    }
    NtClose(ve);
  }
  if (!ok) {
    HANDLE sf = open_reg_key(
      hkcu, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\"
            L"Shell Folders");
    if (sf) {
      ok = read_reg_string(sf, L"Local AppData", out, cap);
      NtClose(sf);
    }
  }
  NtClose(hkcu);
  return ok;
}

static void expand_dump_folder(const WCHAR *raw, WCHAR *out, SIZE_T cap)
{
  WCHAR expanded[WER_DUMP_FOLDER_MAX];
  DWORD n = ExpandEnvironmentStringsW(raw, expanded, WER_DUMP_FOLDER_MAX);
  if (!n || n >= WER_DUMP_FOLDER_MAX) {
    SIZE_T pos = 0;
    append_str(expanded, WER_DUMP_FOLDER_MAX, &pos, raw);
  }
  static const WCHAR local_app[] = L"%LOCALAPPDATA%";
  if (starts_with_ci(expanded, local_app)) {
    WCHAR base[WER_DUMP_FOLDER_MAX];
    WCHAR profile[WER_DUMP_FOLDER_MAX];
    SIZE_T pos = 0;
    if (resolve_hkcu_local_appdata(base, WER_DUMP_FOLDER_MAX)) {
      append_str(out, cap, &pos, base);
    }
    else {
      DWORD plen =
        GetEnvironmentVariableW(L"USERPROFILE", profile, WER_DUMP_FOLDER_MAX);
      if (plen && plen < WER_DUMP_FOLDER_MAX) {
        append_str(out, cap, &pos, profile);
        append_str(out, cap, &pos, L"\\AppData\\Local");
      }
      else {
        append_str(out, cap, &pos,
                   L"C:\\Windows\\System32\\config\\systemprofile"
                   L"\\AppData\\Local");
      }
    }
    append_str(out, cap, &pos, expanded + str_len(local_app));
  }
  else {
    SIZE_T pos = 0;
    append_str(out, cap, &pos, expanded);
  }
  SIZE_T len = str_len(out);
  while (len > 3 && (out[len - 1] == L'\\' || out[len - 1] == L'/'))
    out[--len] = 0;
}

static void extract_leaf(const WCHAR *path, WCHAR *out, SIZE_T cap)
{
  const WCHAR *leaf = path;
  for (const WCHAR *p = path; *p; p++) {
    if (*p == L'\\' || *p == L'/')
      leaf = p + 1;
  }
  SIZE_T pos = 0;
  append_str(out, cap, &pos, leaf);
}

static void sanitize_name(WCHAR *s)
{
  for (WCHAR *p = s; *p; p++) {
    WCHAR c = *p;
    if (c < 0x20 || c == L'\\' || c == L'/' || c == L':' || c == L'*' ||
        c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|')
      *p = L'_';
  }
}

static BOOL ensure_directory(const WCHAR *folder)
{
  WCHAR buf[WER_DUMP_FOLDER_MAX];
  SIZE_T len = str_len(folder);
  if (!len || len >= WER_DUMP_FOLDER_MAX)
    return FALSE;
  memcpy(buf, folder, (len + 1) * sizeof(WCHAR));
  SIZE_T start = 0;
  if (len >= 2 && buf[1] == L':')
    start = 3;
  else if (len >= 2 && buf[0] == L'\\' && buf[1] == L'\\')
    start = 2;
  for (SIZE_T i = start; i <= len; i++) {
    if (i == len || buf[i] == L'\\' || buf[i] == L'/') {
      WCHAR saved = buf[i];
      buf[i] = 0;
      if (buf[0] && !CreateDirectoryW(buf, nullptr)) {
        DWORD err = GetLastError();
        if (err != ERROR_ALREADY_EXISTS_ && i == len) {
          buf[i] = saved;
          return FALSE;
        }
      }
      buf[i] = saved;
    }
  }
  return TRUE;
}

static ULONG64 filetime_u64(FILETIME ft)
{
  return ((ULONG64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

static void prune_dumps(const WCHAR *folder, ULONG max_count)
{
  ULONG keep = max_count ? max_count - 1u : 0u;
  WCHAR pattern[WER_PATH_MAX];
  SIZE_T pos = 0;
  if (!append_str(pattern, WER_PATH_MAX, &pos, folder) ||
      !append_str(pattern, WER_PATH_MAX, &pos, L"\\*.dmp"))
    return;
  ULONG64 floor_time = 0;
  for (ULONG pass = 0; pass < 256u; pass++) {
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE)
      return;
    ULONG count = 0;
    ULONG64 oldest_time = ~0ull;
    WCHAR oldest_name[WER_NAME_MAX];
    oldest_name[0] = 0;
    do {
      if (fd.dwFileAttributes & FILE_ATTR_DIRECTORY_)
        continue;
      count++;
      ULONG64 t = filetime_u64(fd.ftLastWriteTime);
      if (t > floor_time && t < oldest_time) {
        oldest_time = t;
        SIZE_T npos = 0;
        append_str(oldest_name, WER_NAME_MAX, &npos, fd.cFileName);
      }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    if (count <= keep || !oldest_name[0])
      return;
    WCHAR full[WER_PATH_MAX];
    SIZE_T fpos = 0;
    if (!append_str(full, WER_PATH_MAX, &fpos, folder) ||
        !append_str(full, WER_PATH_MAX, &fpos, L"\\") ||
        !append_str(full, WER_PATH_MAX, &fpos, oldest_name))
      return;
    if (!DeleteFileW(full))
      floor_time = oldest_time;
    else if (count - 1u <= keep)
      return;
  }
}

static HANDLE create_dump_file(const WCHAR *folder, const WCHAR *image_name,
                               ULONG pid, WCHAR *out_path, SIZE_T out_cap)
{
  WCHAR safe[WER_NAME_MAX];
  SIZE_T spos = 0;
  append_str(safe, WER_NAME_MAX, &spos,
             image_name[0] ? image_name : L"process");
  sanitize_name(safe);
  for (ULONG suffix = 0; suffix < 1000u; suffix++) {
    SIZE_T pos = 0;
    BOOL ok = append_str(out_path, out_cap, &pos, folder) &&
              append_str(out_path, out_cap, &pos, L"\\") &&
              append_str(out_path, out_cap, &pos, safe);
    if (ok && suffix) {
      ok = append_str(out_path, out_cap, &pos, L"(") &&
           append_u32(out_path, out_cap, &pos, suffix) &&
           append_str(out_path, out_cap, &pos, L")");
    }
    ok = ok && append_str(out_path, out_cap, &pos, L".") &&
         append_u32(out_path, out_cap, &pos, pid) &&
         append_str(out_path, out_cap, &pos, L".dmp");
    if (!ok)
      return INVALID_HANDLE_VALUE;
    HANDLE file = CreateFileW(out_path, GENERIC_WRITE, FILE_SHARE_READ,
                              nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
    if (file != INVALID_HANDLE_VALUE)
      return file;
    if (GetLastError() != ERROR_FILE_EXISTS_)
      return INVALID_HANDLE_VALUE;
  }
  return INVALID_HANDLE_VALUE;
}

static BOOL write_with_dll(const WCHAR *dll_name, HANDLE proc, ULONG pid,
                           HANDLE file, ULONG dump_flags,
                           WER_MINIDUMP_EXCEPTION_INFO *exc)
{
  HMODULE mod = LoadLibraryW(dll_name);
  if (!mod)
    return FALSE;
  MINIDUMP_WRITE_FN write_fn =
    (MINIDUMP_WRITE_FN)(void *)GetProcAddress(mod, "MiniDumpWriteDump");
  BOOL ok = FALSE;
  if (write_fn) {
    ok = write_fn(proc, pid, file, dump_flags, exc, nullptr, nullptr);
    if (!ok && exc) {
      SetFilePointer(file, 0, nullptr, FILE_BEGIN);
      SetEndOfFile(file);
      ok = write_fn(proc, pid, file, dump_flags, nullptr, nullptr, nullptr);
    }
  }
  FreeLibrary(mod);
  return ok;
}

static BOOL capture_thread_context(ULONG tid, PCONTEXT ctx)
{
  memset(ctx, 0, sizeof(*ctx));
#ifdef __x86_64__
  ctx->ContextFlags = CONTEXT_FULL | CONTEXT_SEGMENTS;
#else
  ctx->ContextFlags = CONTEXT_FULL;
#endif
  if (!tid)
    return FALSE;
  HANDLE th = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                         tid);
  if (!th)
    th = OpenThread(THREAD_GET_CONTEXT, FALSE, tid);
  if (!th)
    return FALSE;
  BOOL ok = GetThreadContext(th, ctx);
  CloseHandle(th);
  return ok;
}

static BOOL build_exception_info(HANDLE proc, const UCHAR *view, ULONG tid,
                                 PEXCEPTION_RECORD rec, PCONTEXT ctx,
                                 PEXCEPTION_POINTERS ep,
                                 WER_MINIDUMP_EXCEPTION_INFO *out)
{
  ULONG64 exc_raw = 0;
  memcpy(&exc_raw, view + SHARED_EXC_PTRS, sizeof(exc_raw));
  PVOID exc_ptrs = (PVOID)(ULONG_PTR)exc_raw;
  if (exc_ptrs) {
    EXCEPTION_POINTERS client_ep;
    memset(&client_ep, 0, sizeof(client_ep));
    SIZE_T got = 0;
    if (ReadProcessMemory(proc, exc_ptrs, &client_ep, sizeof(client_ep),
                          &got) &&
        got == sizeof(client_ep) && client_ep.ExceptionRecord &&
        ReadProcessMemory(proc, client_ep.ExceptionRecord, rec, sizeof(*rec),
                          &got) &&
        got == sizeof(*rec)) {
      rec->ExceptionRecord = nullptr;
      BOOL have_ctx = FALSE;
      if (client_ep.ContextRecord &&
          ReadProcessMemory(proc, client_ep.ContextRecord, ctx, sizeof(*ctx),
                            &got) &&
          got == sizeof(*ctx)) {
        have_ctx = TRUE;
      }
      if (!have_ctx)
        capture_thread_context(tid, ctx);
      ep->ExceptionRecord = rec;
      ep->ContextRecord = ctx;
      out->ThreadId = tid;
      out->ExceptionPointers = ep;
      out->ClientPointers = FALSE;
      return TRUE;
    }
    out->ThreadId = tid;
    out->ExceptionPointers = exc_ptrs;
    out->ClientPointers = TRUE;
    return TRUE;
  }

  ULONG shared_flags = 0;
  memcpy(&shared_flags, view + SHARED_FLAGS, sizeof(shared_flags));
  if (!(shared_flags & SHARED_FLAG_KERNEL_CRASH))
    return FALSE;

  WER_EXCEPTION_RECORD64 rec64;
  memcpy(&rec64, view + SHARED_EXCEPTION_RECORD, sizeof(rec64));
  if (!rec64.ExceptionCode)
    return FALSE;
  memset(rec, 0, sizeof(*rec));
  rec->ExceptionCode = rec64.ExceptionCode;
  rec->ExceptionFlags = rec64.ExceptionFlags;
  rec->ExceptionRecord = nullptr;
  rec->ExceptionAddress = (PVOID)(ULONG_PTR)rec64.ExceptionAddress;
  rec->NumberParameters =
    rec64.NumberParameters <= 15u ? rec64.NumberParameters : 15u;
  for (ULONG i = 0; i < rec->NumberParameters; i++)
    rec->ExceptionInformation[i] = (ULONG_PTR)rec64.ExceptionInformation[i];
  capture_thread_context(tid, ctx);
  ep->ExceptionRecord = rec;
  ep->ContextRecord = ctx;
  out->ThreadId = tid;
  out->ExceptionPointers = ep;
  out->ClientPointers = FALSE;
  return TRUE;
}

static void write_local_dump(HANDLE base_key, ULONG pid, ULONG tid,
                             const UCHAR *view)
{
  HANDLE proc = OpenProcess(
    PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_DUP_HANDLE, FALSE,
    pid);
  if (!proc)
    proc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
  if (!proc)
    proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ,
                       FALSE, pid);
  if (!proc)
    return;

  WCHAR full_image[WER_PATH_MAX];
  WCHAR image_name[WER_NAME_MAX];
  image_name[0] = 0;
  DWORD image_len = WER_PATH_MAX;
  if (QueryFullProcessImageNameW(proc, 0, full_image, &image_len))
    extract_leaf(full_image, image_name, WER_NAME_MAX);

  WER_DUMP_SETTINGS cfg;
  memset(&cfg, 0, sizeof(cfg));
  SIZE_T fpos = 0;
  append_str(cfg.Folder, WER_DUMP_FOLDER_MAX, &fpos, DEFAULT_DUMP_FOLDER);
  cfg.Count = 10u;
  cfg.Type = 1u;
  cfg.CustomFlags = WER_MINIDUMP_MINI;

  read_settings_from_key(base_key, &cfg);
  if (image_name[0]) {
    HANDLE app_key = open_reg_key(base_key, image_name);
    if (app_key) {
      read_settings_from_key(app_key, &cfg);
      NtClose(app_key);
    }
  }

  if (cfg.Count == 0u) {
    CloseHandle(proc);
    return;
  }

  WCHAR folder[WER_DUMP_FOLDER_MAX];
  expand_dump_folder(cfg.Folder, folder, WER_DUMP_FOLDER_MAX);
  if (!ensure_directory(folder)) {
    CloseHandle(proc);
    return;
  }
  prune_dumps(folder, cfg.Count);

  WCHAR dump_path[WER_PATH_MAX];
  HANDLE file =
    create_dump_file(folder, image_name, pid, dump_path, WER_PATH_MAX);
  if (file == INVALID_HANDLE_VALUE) {
    CloseHandle(proc);
    return;
  }

  ULONG flags;
  if (cfg.Type == 0u)
    flags = cfg.CustomFlags;
  else if (cfg.Type == 1u)
    flags = WER_MINIDUMP_MINI;
  else if (cfg.Type == 2u)
    flags = WER_MINIDUMP_FULL;
  else
    flags = 0u;
  if (flags & WER_MINIDUMP_FULL_MASK)
    flags |= WER_MINIDUMP_IGNORE_INACCESSIBLE;

  EXCEPTION_RECORD local_rec;
  __attribute__((aligned(16))) CONTEXT local_ctx;
  EXCEPTION_POINTERS local_ep;
  WER_MINIDUMP_EXCEPTION_INFO exc;
  WER_MINIDUMP_EXCEPTION_INFO *pexc =
    build_exception_info(proc, view, tid, &local_rec, &local_ctx, &local_ep,
                         &exc)
      ? &exc
      : nullptr;

  BOOL ok = write_with_dll(L"dbgcore.dll", proc, pid, file, flags, pexc);
  if (!ok) {
    SetFilePointer(file, 0, nullptr, FILE_BEGIN);
    SetEndOfFile(file);
    ok = write_with_dll(L"dbghelp.dll", proc, pid, file, flags, pexc);
  }
  CloseHandle(file);
  if (!ok)
    DeleteFileW(dump_path);
  CloseHandle(proc);
}

void entry(void)
{
  WER_ARGS args;
  parse_args(GetCommandLineW(), &args);
  if (!args.UserCrash || !args.Pid || !args.Shared)
    ExitProcess(E_INVALIDARG_);
  PUCHAR view = MapViewOfFile(args.Shared, FILE_MAP_READ | FILE_MAP_WRITE, 0,
                              0, SHARED_SIZE);
  if (!view)
    ExitProcess(GetLastError() | 0x80070000u);
  DWORD status = E_INVALIDARG_;
  if (*(PULONG)view == SHARED_SIZE &&
      *(PULONG)(view + SHARED_PROCESS) == args.Pid) {
    HANDLE base_key = open_reg_key(nullptr, LOCAL_DUMPS_KEY);
    if (base_key) {
      ULONG tid = args.Tid ? args.Tid : *(PULONG)(view + SHARED_THREAD);
      write_local_dump(base_key, args.Pid, tid, view);
      NtClose(base_key);
    }
    *(PULONG)(view + SHARED_RESULT) = 0;
    status = 0;
  }
  UnmapViewOfFile(view);
  CloseHandle(args.Shared);
  ExitProcess(status);
}
