/*
 * classes programs serve to other processes. registering a local server class object marshals its IClassFactory as a
 * standard object reference into a machine wide table. a program asking for the class finds the reference there, or
 * starts the program under HKCR\CLSID\{clsid}\LocalServer32 and waits for the reference to appear, then unmarshals it
 * into a proxy.
 *
 * on windows the service control manager and rpcss do this, here the table is a named section and a mutex.
 */
#include "orpc.h"

#define CLASS_TABLE_ENTRIES 128
#define CLASS_OBJREF_MAX 320
#define CLASS_START_TIMEOUT_MS 120000
#define CLASS_EXIT_GRACE_MS 30000
#define CLASS_POLL_MS 25
#define LS_E_EXEC_FAILURE ((HRESULT)0x80080005)

typedef struct CLASS_ENTRY_SHARED {
    ULONG Used;
    CLSID Clsid;
    DWORD Pid;
    ULONG64 Created;
    DWORD Cookie;
    DWORD Flags;
    ULONG ObjrefSize;
    BYTE Objref[CLASS_OBJREF_MAX];
} CLASS_ENTRY_SHARED;

typedef struct CLASS_TABLE {
    ULONG Magic;
    ULONG Serial;
    CLASS_ENTRY_SHARED Entries[CLASS_TABLE_ENTRIES];
} CLASS_TABLE;

#define CLASS_TABLE_MAGIC 0x4d434c54
/* The width uses reserved bits of Flags so older processes can still read the same table. */
#define CLASS_WIDTH_32 0x40000000u
#define CLASS_WIDTH_64 0x80000000u
#define CLASS_WIDTH_MASK (CLASS_WIDTH_32 | CLASS_WIDTH_64)

static CLASS_TABLE *g_table;
static HANDLE g_mutex;
static SRWLOCK g_open_lock = SRWLOCK_INIT;

/* this process's registrations, whose marshaled references keep the factories alive. */
typedef struct LOCAL_CLASS {
    struct LOCAL_CLASS *Next;
    DWORD Cookie;
    ULONG Size;
    BYTE Objref[CLASS_OBJREF_MAX];
} LOCAL_CLASS;

static LOCAL_CLASS *g_local;
static SRWLOCK g_local_lock = SRWLOCK_INIT;

static ULONG64 process_created(HANDLE process)
{
    FILETIME created, exited, kernel, user;
    return GetProcessTimes(process, &created, &exited, &kernel, &user) ?
               ((ULONG64)created.dwHighDateTime << 32) | created.dwLowDateTime : 0;
}

static ULONG64 process_info(DWORD pid, BOOL *denied, DWORD *bits)
{
    if (denied)
        *denied = FALSE;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    ULONG64 value = 0;
    if (process) {
        value = process_created(process);
        BOOL wow64;
        if (bits && IsWow64Process(process, &wow64))
            *bits = wow64 ? 32 : 64;
        CloseHandle(process);
    } else if (denied && GetLastError() == ERROR_ACCESS_DENIED) {
        *denied = TRUE;
    }
    return value;
}

/* registrations of processes that are gone do not count. */
static BOOL alive(const CLASS_ENTRY_SHARED *e, DWORD *bits)
{
    if (!e->Created)
        return FALSE;
    BOOL denied = FALSE;
    return process_info(e->Pid, &denied, bits) == e->Created || denied;
}

static HRESULT table_open(void)
{
    if (g_table)
        return S_OK;
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&g_open_lock);
    if (!g_table) {
        PSECURITY_DESCRIPTOR mutex_sd = OleUserDescriptor(0x1F0001), section_sd = OleUserDescriptor(0xF001F);
        SECURITY_ATTRIBUTES mutex_sa = {sizeof(mutex_sa), mutex_sd, FALSE}, section_sa = {sizeof(section_sa), section_sd, FALSE};
        HANDLE mutex = CreateMutexW(&mutex_sa, FALSE, L"Global\\ComClassTableLock");
        HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, &section_sa, PAGE_READWRITE, 0, sizeof(CLASS_TABLE),
                                            L"Global\\ComClassTable");
        HeapFree(GetProcessHeap(), 0, mutex_sd);
        HeapFree(GetProcessHeap(), 0, section_sd);
        CLASS_TABLE *table = section ? MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(CLASS_TABLE)) : nullptr;
        if (!mutex || !table) {
            if (section)
                CloseHandle(section);
            if (mutex)
                CloseHandle(mutex);
            hr = E_OUTOFMEMORY;
        } else {
            g_mutex = mutex;
            g_table = table;
        }
    }
    ReleaseSRWLockExclusive(&g_open_lock);
    return hr;
}

static void table_lock(void)
{
    WaitForSingleObject(g_mutex, INFINITE);
    if (g_table->Magic != CLASS_TABLE_MAGIC) {
        memset(g_table, 0, sizeof(*g_table));
        g_table->Magic = CLASS_TABLE_MAGIC;
    }
}

static void table_unlock(void)
{
    ReleaseMutex(g_mutex);
}

/* ------------------------------------------------------------------ serving a class */

HRESULT OrpcClassPublish(REFCLSID clsid, IUnknown *factory, DWORD flags, DWORD cookie)
{
    HRESULT hr = table_open();
    if (FAILED(hr))
        return hr;
    IStream *stream;
    hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
    if (FAILED(hr))
        return hr;
    hr = CoMarshalInterface(stream, &IID_IClassFactory, factory, MSHCTX_LOCAL, nullptr, MSHLFLAGS_TABLESTRONG);
    if (FAILED(hr)) {
        stream->lpVtbl->Release(stream);
        return hr;
    }
    LARGE_INTEGER zero = {};
    ULARGE_INTEGER end;
    stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_CUR, &end);
    stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
    ULONG size = (ULONG)end.QuadPart;
    LOCAL_CLASS *local = size <= CLASS_OBJREF_MAX ? OleAllocZero(sizeof(*local)) : nullptr;
    if (!local) {
        CoReleaseMarshalData(stream);
        stream->lpVtbl->Release(stream);
        return size > CLASS_OBJREF_MAX ? E_FAIL : E_OUTOFMEMORY;
    }
    ULONG done = 0;
    stream->lpVtbl->Read(stream, local->Objref, size, &done);
    stream->lpVtbl->Release(stream);
    local->Size = size;
    local->Cookie = cookie;

    table_lock();
    CLASS_ENTRY_SHARED *slot = nullptr;
    for (ULONG i = 0; i < CLASS_TABLE_ENTRIES; i++) {
        CLASS_ENTRY_SHARED *e = &g_table->Entries[i];
        if (e->Used && !alive(e, nullptr))
            e->Used = 0;
        if (!e->Used && !slot)
            slot = e;
    }
    if (slot) {
        slot->Clsid = *clsid;
        slot->Pid = GetCurrentProcessId();
        slot->Created = process_created(GetCurrentProcess());
        slot->Cookie = cookie;
        slot->Flags = (flags & ~CLASS_WIDTH_MASK) | (sizeof(void *) == 4 ? CLASS_WIDTH_32 : CLASS_WIDTH_64);
        slot->ObjrefSize = size;
        memcpy(slot->Objref, local->Objref, size);
        slot->Used = 1;
        g_table->Serial++;
    }
    table_unlock();
    if (!slot) {
        IStream *again;
        if (SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &again))) {
            ULONG written;
            again->lpVtbl->Write(again, local->Objref, size, &written);
            again->lpVtbl->Seek(again, zero, STREAM_SEEK_SET, nullptr);
            CoReleaseMarshalData(again);
            again->lpVtbl->Release(again);
        }
        OleFree(local);
        return E_OUTOFMEMORY;
    }
    AcquireSRWLockExclusive(&g_local_lock);
    local->Next = g_local;
    g_local = local;
    ReleaseSRWLockExclusive(&g_local_lock);
    return S_OK;
}

void OrpcClassRevoke(DWORD cookie)
{
    if (!g_table)
        return;
    table_lock();
    for (ULONG i = 0; i < CLASS_TABLE_ENTRIES; i++) {
        CLASS_ENTRY_SHARED *e = &g_table->Entries[i];
        if (e->Used && e->Pid == GetCurrentProcessId() && e->Cookie == cookie)
            e->Used = 0;
    }
    table_unlock();
    LOCAL_CLASS *local = nullptr;
    AcquireSRWLockExclusive(&g_local_lock);
    for (LOCAL_CLASS **link = &g_local; *link; link = &(*link)->Next)
        if ((*link)->Cookie == cookie) {
            local = *link;
            *link = local->Next;
            break;
        }
    ReleaseSRWLockExclusive(&g_local_lock);
    if (!local)
        return;
    /* dropping the table's reference releases the factory. */
    IStream *stream;
    if (SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) {
        ULONG written;
        LARGE_INTEGER zero = {};
        stream->lpVtbl->Write(stream, local->Objref, local->Size, &written);
        stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
        CoReleaseMarshalData(stream);
        stream->lpVtbl->Release(stream);
    }
    OleFree(local);
}

/* ------------------------------------------------------------------ asking for a class */

/* the class's local server command line, with -Embedding appended. */
static BOOL local_server_command(REFCLSID clsid, REGSAM access, WCHAR *out, DWORD chars)
{
    HKEY key = nullptr;
    if (OleOpenClassKey(clsid, L"LocalServer32", access, &key))
        return FALSE;
    WCHAR raw[MAX_PATH + 64];
    DWORD type, size = sizeof(raw) - sizeof(WCHAR);
    LSTATUS status = RegQueryValueExW(key, nullptr, nullptr, &type, (BYTE *)raw, &size);
    RegCloseKey(key);
    if (status || (type != REG_SZ && type != REG_EXPAND_SZ) || size < sizeof(WCHAR))
        return FALSE;
    raw[size / sizeof(WCHAR)] = 0;
    WCHAR expanded[MAX_PATH + 64];
    DWORD n = type == REG_EXPAND_SZ ? ExpandEnvironmentStringsW(raw, expanded, RTL_NUMBER_OF(expanded)) : 0;
    const WCHAR *command = n && n <= RTL_NUMBER_OF(expanded) ? expanded : raw;
    if (wcslen(command) + 16 > chars)
        return FALSE;
    wcscpy(out, command);
    if (!wcsstr(out, L"-Embedding") && !wcsstr(out, L"/Embedding"))
        wcscat(out, L" -Embedding");
    return TRUE;
}

/* a value of a key below HKCR, in the text a program can compare, false when it is not a string. */
static BOOL class_text(LPCWSTR key_path, LPCWSTR name, REGSAM access, WCHAR *out, DWORD chars)
{
    HKEY key;
    if (OleOpenClassesKey(key_path, access, &key))
        return FALSE;
    DWORD type, bytes = (chars - 1) * sizeof(WCHAR);
    LSTATUS status = RegQueryValueExW(key, name, nullptr, &type, (BYTE *)out, &bytes);
    RegCloseKey(key);
    if (status || type != REG_SZ)
        return FALSE;
    out[bytes / sizeof(WCHAR)] = 0;
    return TRUE;
}

/* the AppID of the class says RunAs, and what it says is the user who is logged on. */
static BOOL runs_as_interactive_user(REFCLSID clsid, REGSAM access)
{
    WCHAR path[96], appid[64], runas[48];
    wcscpy(path, L"CLSID\\");
    OleFormatGuid(clsid, path + 6);
    if (!class_text(path, L"AppID", access, appid, RTL_NUMBER_OF(appid)) || wcslen(appid) > 38)
        return FALSE;
    wcscpy(path, L"AppID\\");
    wcscat(path, appid);
    return class_text(path, L"RunAs", access, runas, RTL_NUMBER_OF(runas)) && !_wcsicmp(runas, L"Interactive User");
}

typedef struct CLASS_LAUNCH {
    WCHAR Command[1024];
    GUID AppId;
    BOOL Surrogate;
    BOOL Interactive;
    BOOL NativeSurrogate;
} CLASS_LAUNCH;

static void class_key_path(REFCLSID clsid, WCHAR *path, DWORD chars)
{
    (void)chars;
    wcscpy(path, L"CLSID\\");
    OleFormatGuid(clsid, path + 6);
}

/*
 * the AppID of a class and the DllSurrogate of that AppID. a class of a library with DllSurrogate runs in a surrogate:
 * the dllhost of the view of the class when the value is empty, told the AppID by /Processid, otherwise the program
 * the value names, told the class and -Embedding. LocalServer32 still wins for a class that has both.
 */
static BOOL launch_info(REFCLSID clsid, DWORD bits, CLASS_LAUNCH *launch)
{
    memset(launch, 0, sizeof(*launch));
    REGSAM access = KEY_READ | (bits == 32 ? KEY_WOW64_32KEY : bits == 64 ? KEY_WOW64_64KEY : 0);
    if (local_server_command(clsid, access, launch->Command, RTL_NUMBER_OF(launch->Command))) {
        launch->Interactive = runs_as_interactive_user(clsid, access);
        return TRUE;
    }
    WCHAR path[128], appid[64], app_path[96], raw[MAX_PATH], command[MAX_PATH + 128];
    class_key_path(clsid, path, RTL_NUMBER_OF(path));
    if (!class_text(path, L"AppID", access, appid, RTL_NUMBER_OF(appid)) || appid[0] != L'{' || wcslen(appid) > 38)
        return FALSE;
    wcscpy(app_path, L"AppID\\");
    wcscat(app_path, appid);
    HKEY aliases;
    if (OleOpenClassesKey(app_path, access, &aliases))
        return FALSE;
    DWORD type, bytes = sizeof(raw) - sizeof(WCHAR);
    LSTATUS status = RegQueryValueExW(aliases, L"DllSurrogate", nullptr, &type, (BYTE *)raw, &bytes);
    RegCloseKey(aliases);
    if (status || (type != REG_SZ && type != REG_EXPAND_SZ) || bytes >= sizeof(raw))
        return FALSE;
    raw[bytes / sizeof(WCHAR)] = 0;
    /* the surrogate hosts an in process server, not a class that names a program of its own. */
    wcscat(path, L"\\InprocServer32");
    HKEY inproc;
    if (OleOpenClassesKey(path, access, &inproc))
        return FALSE;
    RegCloseKey(inproc);
    WCHAR expanded[MAX_PATH];
    const WCHAR *custom = raw;
    if (type == REG_EXPAND_SZ) {
        if (!ExpandEnvironmentStringsW(raw, expanded, RTL_NUMBER_OF(expanded)))
            return FALSE;
        custom = expanded;
    }
    launch->Surrogate = TRUE;
    if (!OleParseGuid(appid, &launch->AppId))
        return FALSE;
    launch->Interactive = class_text(app_path, L"RunAs", access, command, 48) && !_wcsicmp(command, L"Interactive User");
    if (custom[0]) {
        WCHAR class_text_value[64];
        OleFormatGuid(clsid, class_text_value);
        _snwprintf(launch->Command, RTL_NUMBER_OF(launch->Command), L"%ls %ls -Embedding", custom,
                   class_text_value);
    } else {
        /* Without an explicit width, the default surrogate follows the caller. */
        BOOL wow = bits ? bits == 32 : sizeof(void *) == 4;
        launch->NativeSurrogate = !wow;
        _snwprintf(launch->Command, RTL_NUMBER_OF(launch->Command), L"%%SystemRoot%%\\%ls\\DllHost.exe /Processid:%ls",
                   wow ? L"SysWOW64" : L"System32", appid);
    }
    launch->Command[RTL_NUMBER_OF(launch->Command) - 1] = 0;
    if (!ExpandEnvironmentStringsW(launch->Command, command, RTL_NUMBER_OF(command)))
        return FALSE;
    lstrcpynW(launch->Command, command, RTL_NUMBER_OF(launch->Command));
    return TRUE;
}

typedef DWORD(WINAPI *LAUNCH_UNELEVATED)(LPCWSTR application, LPCWSTR command_line, LPCWSTR directory, DWORD flags,
                                         const STARTUPINFOW *startup, PROCESS_INFORMATION *info, DWORD *elevation);

/*
 * starts the server. a class that runs as the interactive user gets the process of that user's own rights, which for a
 * program that is elevated is its token without the administrator half, from the broker in services.exe, the place
 * dcom's launcher service has on windows. a machine that has none starts it as the caller does.
 */
static BOOL start_server(CLASS_LAUNCH *launch, PROCESS_INFORMATION *info)
{
    STARTUPINFOW startup = {sizeof(startup)};
    if (launch->Interactive) {
        HMODULE advapi32 = LoadLibraryW(L"advapi32.dll");
        LAUNCH_UNELEVATED broker =
            advapi32 ? (LAUNCH_UNELEVATED)(void *)GetProcAddress(advapi32, "LaunchUnelevated") : nullptr;
        DWORD elevation;
        if (broker && broker(nullptr, launch->Command, nullptr, 0, &startup, info, &elevation) == ERROR_SUCCESS)
            return TRUE;
    }
    /* The launch broker is native. A direct launch from WOW64 must also resolve native System32. */
    BOOL unredirected = launch->NativeSurrogate && sizeof(void *) == 4;
    void *redirection;
    if (unredirected && !Wow64DisableWow64FsRedirection(&redirection))
        return FALSE;
    BOOL started = CreateProcessW(nullptr, launch->Command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, info);
    if (unredirected)
        Wow64RevertWow64FsRedirection(redirection);
    return started;
}

/* copies a served class's reference out of the table, false if the class is not served. */
static BOOL find_class(REFCLSID clsid, DWORD bits, BYTE *objref, ULONG *size)
{
    BOOL found = FALSE;
    table_lock();
    for (ULONG i = 0; i < CLASS_TABLE_ENTRIES && !found; i++) {
        CLASS_ENTRY_SHARED *e = &g_table->Entries[i];
        if (!e->Used || !IsEqualCLSID(&e->Clsid, clsid))
            continue;
        DWORD width = e->Flags & CLASS_WIDTH_MASK;
        DWORD server_bits = width == CLASS_WIDTH_32 ? 32 : width == CLASS_WIDTH_64 ? 64 : 0;
        /* A registration from an older publisher has no recorded width. */
        if (!alive(e, bits && !server_bits ? &server_bits : nullptr)) {
            e->Used = 0;
            continue;
        }
        if (bits && bits != server_bits)
            continue;
        memcpy(objref, e->Objref, e->ObjrefSize);
        *size = e->ObjrefSize;
        if (e->Flags & REGCLS_SINGLEUSE)
            e->Used = 0;
        found = TRUE;
    }
    table_unlock();
    return found;
}

HRESULT OrpcClassGet(REFCLSID clsid, DWORD context, REFIID iid, void **object)
{
    HRESULT hr = table_open();
    if (FAILED(hr))
        return hr;
    BYTE objref[CLASS_OBJREF_MAX];
    ULONG size = 0;
    HANDLE process = nullptr;
    DWORD bits = (context & CLSCTX_ACTIVATE_32_BIT_SERVER) ? 32 :
                 (context & CLSCTX_ACTIVATE_64_BIT_SERVER) ? 64 : 0;
    if (!find_class(clsid, bits, objref, &size)) {
        CLASS_LAUNCH launch;
        if (!launch_info(clsid, bits, &launch))
            return REGDB_E_CLASSNOTREG;
        /*
         * Serialize launches for each AppID. After taking the gate, reuse a registration
         * for the requested width if another caller already started it.
         */
        WCHAR gate_name[96] = L"Global\\MimeClassLaunch-";
        SIZE_T gate_at = wcslen(gate_name);
        if (launch.Surrogate)
            OleFormatGuid(&launch.AppId, gate_name + gate_at);
        else
            OleFormatGuid(clsid, gate_name + gate_at);
        HANDLE gate = CreateMutexW(nullptr, FALSE, gate_name);
        if (gate)
            WaitForSingleObject(gate, INFINITE);
        if (find_class(clsid, bits, objref, &size)) {
            if (gate) {
                ReleaseMutex(gate);
                CloseHandle(gate);
            }
            goto unmarshal;
        }
        PROCESS_INFORMATION info;
        if (!start_server(&launch, &info)) {
            if (gate) {
                ReleaseMutex(gate);
                CloseHandle(gate);
            }
            return LS_E_EXEC_FAILURE;
        }
        CloseHandle(info.hThread);
        process = info.hProcess;
        ULONGLONG now = GetTickCount64(), deadline = now + CLASS_START_TIMEOUT_MS;
        BOOL exited = FALSE;
        BOOL got = find_class(clsid, bits, objref, &size);
        while (!got && now < deadline) {
            DWORD poll = (DWORD)min(CLASS_POLL_MS, deadline - now);
            if (exited) {
                Sleep(poll);
            } else {
                DWORD wait = WaitForSingleObject(process, poll);
                if (wait == WAIT_OBJECT_0) {
                    exited = TRUE;
                    /* The launch process can delegate registration to a child. */
                    ULONGLONG grace_end = GetTickCount64() + CLASS_EXIT_GRACE_MS;
                    deadline = min(deadline, grace_end);
                } else if (wait != WAIT_TIMEOUT) {
                    break;
                }
            }
            now = GetTickCount64();
            got = find_class(clsid, bits, objref, &size);
        }
        CloseHandle(process);
        if (gate) {
            ReleaseMutex(gate);
            CloseHandle(gate);
        }
        if (!got)
            return LS_E_EXEC_FAILURE;
    }
unmarshal:
    IStream *stream;
    hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
    if (FAILED(hr))
        return hr;
    ULONG written;
    LARGE_INTEGER zero = {};
    stream->lpVtbl->Write(stream, objref, size, &written);
    stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
    hr = CoUnmarshalInterface(stream, iid, object);
    stream->lpVtbl->Release(stream);
    return hr;
}

/* ------------------------------------------------------------------ surrogate hosts */

static BOOL default_text(HKEY key, WCHAR *out, DWORD chars)
{
    WCHAR raw[MAX_PATH];
    DWORD type, bytes = sizeof(raw) - sizeof(WCHAR);
    LSTATUS status = RegQueryValueExW(key, nullptr, nullptr, &type, (BYTE *)raw, &bytes);
    if (status || (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(WCHAR))
        return FALSE;
    raw[bytes / sizeof(WCHAR)] = 0;
    if (type == REG_EXPAND_SZ)
        return ExpandEnvironmentStringsW(raw, out, chars) != 0 && out[0] != 0;
    if (wcslen(raw) >= chars)
        return FALSE;
    wcscpy(out, raw);
    return out[0] != 0;
}

typedef HRESULT(WINAPI *DLL_GET_CLASS_OBJECT)(REFCLSID, REFIID, void **);

/* registers every class of the AppID in one view of the registry, each class once. */
static ULONG register_appid_view(HKEY root, LPCWSTR classes_path, const WCHAR *appid, GUID *seen, ULONG seen_count)
{
    HKEY classes;
    if (RegOpenKeyExW(root, classes_path, 0, KEY_READ, &classes))
        return 0;
    ULONG registered = 0;
    for (DWORD index = 0;; index++) {
        WCHAR name[64];
        DWORD chars = RTL_NUMBER_OF(name);
        if (RegEnumKeyExW(classes, index, name, &chars, nullptr, nullptr, nullptr, nullptr))
            break;
        CLSID clsid;
        if (!OleParseGuid(name, &clsid))
            continue;
        BOOL duplicate = FALSE;
        for (ULONG i = 0; i < seen_count && !duplicate; i++)
            duplicate = IsEqualCLSID(&seen[i], &clsid);
        if (duplicate)
            continue;
        WCHAR path[128], class_appid[64];
        class_key_path(&clsid, path, RTL_NUMBER_OF(path));
        if (!class_text(path, L"AppID", KEY_READ, class_appid, RTL_NUMBER_OF(class_appid)) || _wcsicmp(class_appid, appid))
            continue;
        HKEY inproc;
        if (OleOpenClassKey(&clsid, L"InprocServer32", KEY_READ, &inproc))
            continue;
        WCHAR dll[MAX_PATH];
        BOOL has_dll = default_text(inproc, dll, RTL_NUMBER_OF(dll));
        RegCloseKey(inproc);
        if (!has_dll)
            continue;
        HMODULE module = LoadLibraryExW(dll, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!module)
            continue;
        DLL_GET_CLASS_OBJECT get = (DLL_GET_CLASS_OBJECT)(void *)GetProcAddress(module, "DllGetClassObject");
        IClassFactory *factory = nullptr;
        HRESULT hr = get ? get(&clsid, &IID_IClassFactory, (void **)&factory) : REGDB_E_CLASSNOTREG;
        BOOL kept = FALSE;
        if (SUCCEEDED(hr) && factory) {
            DWORD cookie;
            hr = CoRegisterClassObject(&clsid, (IUnknown *)factory, CLSCTX_LOCAL_SERVER, REGCLS_MULTIPLEUSE, &cookie);
            if (SUCCEEDED(hr)) {
                registered++;
                seen[seen_count++] = clsid;
                kept = TRUE;
            }
            factory->lpVtbl->Release(factory);
        }
        if (!kept)
            FreeLibrary(module);
    }
    RegCloseKey(classes);
    return registered;
}

static void write_surrogate_marker(const WCHAR *appid, ULONG classes)
{
    HKEY key;
    RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MimeBatch9Rpcss", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                    nullptr);
    if (key)
        RegCloseKey(key);
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MimeBatch9Rpcss\\Host", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                        nullptr))
        return;
    WCHAR path[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    DWORD pid = GetCurrentProcessId(), bits = sizeof(void *) * 8, session = 0;
    ProcessIdToSessionId(pid, &session);
    RegSetValueExW(key, L"Path", 0, REG_SZ, (const BYTE *)path, (length + 1) * sizeof(WCHAR));
    RegSetValueExW(key, L"Pid", 0, REG_DWORD, (const BYTE *)&pid, sizeof(pid));
    RegSetValueExW(key, L"Bits", 0, REG_DWORD, (const BYTE *)&bits, sizeof(bits));
    RegSetValueExW(key, L"Session", 0, REG_DWORD, (const BYTE *)&session, sizeof(session));
    RegSetValueExW(key, L"Classes", 0, REG_DWORD, (const BYTE *)&classes, sizeof(classes));
    RegSetValueExW(key, L"AppID", 0, REG_SZ, (const BYTE *)appid, (wcslen(appid) + 1) * sizeof(WCHAR));
    RegCloseKey(key);
}

/*
 * dllhost of the view of the AppID starts here. it loads the InprocServer32 of every class whose AppID names it and
 * publishes their factories for the machine, so the first class starts the host and the later classes of the AppID find
 * it as the same process.
 */
HRESULT WINAPI CoSurrogateRegisterAppId(LPCWSTR appid)
{
    if (!appid)
        return E_INVALIDARG;
    GUID parsed;
    if (!OleParseGuid(appid, &parsed))
        return E_INVALIDARG;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
        return hr;
    GUID seen[128];
    ULONG count = 0;
    count += register_appid_view(HKEY_CURRENT_USER, L"Software\\Classes\\CLSID", appid, seen, count);
    count += register_appid_view(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\CLSID", appid, seen, count);
    write_surrogate_marker(appid, count);
    return count ? S_OK : REGDB_E_CLASSNOTREG;
}
