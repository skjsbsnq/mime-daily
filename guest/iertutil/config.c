#include "iertutil_private.h"
#include "iertutil_settings.h"

#define NOT_FOUND ((HRESULT)0x80070002L)
#define SMALL_BUFFER ((HRESULT)0x8007007AL)

WINBASEAPI BOOL WINAPI OpenProcessToken(HANDLE process, DWORD access, PHANDLE token);
WINBASEAPI BOOL WINAPI GetTokenInformation(HANDLE token, DWORD klass, LPVOID info, DWORD length, PDWORD returned);
WINBASEAPI BOOL WINAPI ImpersonateLoggedOnUser(HANDLE token);
WINBASEAPI BOOL WINAPI RevertToSelf(void);
WINBASEAPI HANDLE WINAPI RegisterEventSourceW(LPCWSTR server, LPCWSTR source);
WINBASEAPI BOOL WINAPI DeregisterEventSource(HANDLE log);
WINBASEAPI BOOL WINAPI ReportEventW(HANDLE log, WORD type, WORD category, DWORD id, PSID user, WORD strings,
                                    DWORD size, LPCWSTR *texts, LPVOID data);

#define TOKEN_QUERY_ 0x0008
#define TOKEN_INTEGRITY_LEVEL_ 25
#define TOKEN_IS_APP_CONTAINER_ 29
#define EVENTLOG_ERROR_TYPE_ 1
#define ERROR_BAD_CONFIGURATION_ 1610

/* ------------------------------------------------------------------ the state of the process */

typedef struct IE_PROCESS {
    BOOL Ready, AppContainer, Low, Medium, High;
} IE_PROCESS;

static IE_PROCESS g_process;

/* GetCurrentProcessIntegrityLevel: medium when the token cannot be read, high from the high level up. */
static const IE_PROCESS *process_state(void)
{
    if (g_process.Ready)
        return &g_process;
    IE_PROCESS state = {TRUE};
    HANDLE token = nullptr;
    DWORD rid = 0x2000;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY_, &token)) {
        BYTE buffer[64];
        DWORD size = 0, container = 0;
        if (GetTokenInformation(token, TOKEN_INTEGRITY_LEVEL_, buffer, sizeof(buffer), &size)) {
            const BYTE *sid = *(const BYTE **)buffer;
            if (sid[1])
                memcpy(&rid, sid + 8 + 4 * (sid[1] - 1), sizeof(rid));
        }
        if (GetTokenInformation(token, TOKEN_IS_APP_CONTAINER_, &container, sizeof(container), &size))
            state.AppContainer = container != 0;
        CloseHandle(token);
    }
    if (rid < 0x2000)
        state.Low = TRUE;
    else if (rid >= 0x3000)
        state.High = TRUE;
    else
        state.Medium = TRUE;
    g_process = state;
    return &g_process;
}

#define IE_CFG_MAX_ENTRIES 32
#define IE_CFG_STR_MAX 260

typedef struct IE_CFG_DWORD {
  DWORD Id;
  DWORD Value;
} IE_CFG_DWORD;

typedef struct IE_CFG_BOOL {
  DWORD Id;
  BOOLEAN Value;
} IE_CFG_BOOL;

typedef struct IE_CFG_STR {
  DWORD Id;
  WCHAR Text[IE_CFG_STR_MAX];
} IE_CFG_STR;

static SRWLOCK g_cfg_lock = SRWLOCK_INIT;
static IE_CFG_DWORD g_cfg_dwords[IE_CFG_MAX_ENTRIES];
static DWORD g_cfg_dword_count;
static IE_CFG_BOOL g_cfg_bools[IE_CFG_MAX_ENTRIES];
static DWORD g_cfg_bool_count;
static IE_CFG_STR g_cfg_strs[16];
static DWORD g_cfg_str_count;
static BOOLEAN g_cfg_initialized;
static const GUID g_cfg_zero_clsid = {0};

HRESULT WINAPI IeConfigInitialize(DWORD flags)
{
  (void)flags;
  if (!g_cfg_initialized) {
    process_state();
    g_cfg_initialized = TRUE;
  }
  return S_OK;
}

DWORD WINAPI IeConfigDword(DWORD id)
{
  AcquireSRWLockShared(&g_cfg_lock);
  for (DWORD i = 0; i < g_cfg_dword_count; i++) {
    if (g_cfg_dwords[i].Id == id) {
      DWORD val = g_cfg_dwords[i].Value;
      ReleaseSRWLockShared(&g_cfg_lock);
      SetLastError(0);
      return val;
    }
  }
  ReleaseSRWLockShared(&g_cfg_lock);

  if (id == IE_CONFIG_PROCESS_KIND) {
    SetLastError(0);
    return 0;
  }

  SetLastError(ERROR_INVALID_PARAMETER);
  return 0;
}

HRESULT WINAPI IeConfigSetDword(DWORD id, DWORD value)
{
  if (!(id & 0x30000000)) {
    return E_INVALIDARG;
  }

  AcquireSRWLockExclusive(&g_cfg_lock);
  for (DWORD i = 0; i < g_cfg_dword_count; i++) {
    if (g_cfg_dwords[i].Id == id) {
      g_cfg_dwords[i].Value = value;
      ReleaseSRWLockExclusive(&g_cfg_lock);
      return S_OK;
    }
  }

  if (g_cfg_dword_count >= IE_CFG_MAX_ENTRIES) {
    ReleaseSRWLockExclusive(&g_cfg_lock);
    return E_OUTOFMEMORY;
  }

  g_cfg_dwords[g_cfg_dword_count].Id = id;
  g_cfg_dwords[g_cfg_dword_count].Value = value;
  g_cfg_dword_count++;
  ReleaseSRWLockExclusive(&g_cfg_lock);
  return S_OK;
}

BOOLEAN WINAPI IeConfigBool(DWORD id)
{
  AcquireSRWLockShared(&g_cfg_lock);
  for (DWORD i = 0; i < g_cfg_bool_count; i++) {
    if (g_cfg_bools[i].Id == id) {
      BOOLEAN val = g_cfg_bools[i].Value;
      ReleaseSRWLockShared(&g_cfg_lock);
      SetLastError(0);
      return val;
    }
  }
  ReleaseSRWLockShared(&g_cfg_lock);

  const IE_PROCESS *state = process_state();
  BOOLEAN value = FALSE;
  switch (id) {
  case IE_CONFIG_APP_CONTAINER:
    value = (BOOLEAN)state->AppContainer;
    break;
  case IE_CONFIG_LOW:
    value = (BOOLEAN)state->Low;
    break;
  case IE_CONFIG_MEDIUM:
    value = (BOOLEAN)state->Medium;
    break;
  case IE_CONFIG_HIGH:
    value = (BOOLEAN)state->High;
    break;
  default:
    if (!(id & 0x30000000)) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return FALSE;
    }
    break;
  }

  SetLastError(0);
  return value;
}

HRESULT WINAPI IeConfigSetBool(DWORD id, BOOLEAN value)
{
  if (!(id & 0x30000000)) {
    return E_INVALIDARG;
  }

  AcquireSRWLockExclusive(&g_cfg_lock);
  for (DWORD i = 0; i < g_cfg_bool_count; i++) {
    if (g_cfg_bools[i].Id == id) {
      g_cfg_bools[i].Value = value ? TRUE : FALSE;
      ReleaseSRWLockExclusive(&g_cfg_lock);
      return S_OK;
    }
  }

  if (g_cfg_bool_count >= IE_CFG_MAX_ENTRIES) {
    ReleaseSRWLockExclusive(&g_cfg_lock);
    return E_OUTOFMEMORY;
  }

  g_cfg_bools[g_cfg_bool_count].Id = id;
  g_cfg_bools[g_cfg_bool_count].Value = value ? TRUE : FALSE;
  g_cfg_bool_count++;
  ReleaseSRWLockExclusive(&g_cfg_lock);
  return S_OK;
}

LPCWSTR WINAPI IeConfigGetString(DWORD id)
{
  if (!(id & 0x30000000)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  AcquireSRWLockShared(&g_cfg_lock);
  for (DWORD i = 0; i < g_cfg_str_count; i++) {
    if (g_cfg_strs[i].Id == id) {
      LPCWSTR text = g_cfg_strs[i].Text;
      ReleaseSRWLockShared(&g_cfg_lock);
      SetLastError(0);
      return text;
    }
  }
  ReleaseSRWLockShared(&g_cfg_lock);

  if (id == 0x10000032u || id == 0x1000002Bu) {
    SetLastError(0);
    return L"Internet Explorer";
  }

  SetLastError(ERROR_FILE_NOT_FOUND);
  return L"";
}

HRESULT WINAPI IeConfigSetString(DWORD id, LPCWSTR value, DWORD len)
{
  if (!(id & 0x30000000) || !value) {
    return E_INVALIDARG;
  }

  SIZE_T copy_len = len ? (SIZE_T)len : wcslen(value);
  if (copy_len >= IE_CFG_STR_MAX) {
    copy_len = IE_CFG_STR_MAX - 1;
  }

  AcquireSRWLockExclusive(&g_cfg_lock);
  for (DWORD i = 0; i < g_cfg_str_count; i++) {
    if (g_cfg_strs[i].Id == id) {
      memcpy(g_cfg_strs[i].Text, value, copy_len * sizeof(WCHAR));
      g_cfg_strs[i].Text[copy_len] = 0;
      ReleaseSRWLockExclusive(&g_cfg_lock);
      return S_OK;
    }
  }

  if (g_cfg_str_count >= RTL_NUMBER_OF(g_cfg_strs)) {
    ReleaseSRWLockExclusive(&g_cfg_lock);
    return E_OUTOFMEMORY;
  }

  g_cfg_strs[g_cfg_str_count].Id = id;
  memcpy(g_cfg_strs[g_cfg_str_count].Text, value, copy_len * sizeof(WCHAR));
  g_cfg_strs[g_cfg_str_count].Text[copy_len] = 0;
  g_cfg_str_count++;
  ReleaseSRWLockExclusive(&g_cfg_lock);
  return S_OK;
}

const GUID *WINAPI IeConfigGetClsid(DWORD id)
{
  if (!(id & 0x10000000)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return &g_cfg_zero_clsid;
  }

  SetLastError(ERROR_FILE_NOT_FOUND);
  return &g_cfg_zero_clsid;
}

/* ------------------------------------------------------------------ the files of the browser profile */

static DWORD g_environment;

/* _InitializeCurrentEnvironment: the desktop family, a program of its own, and the integrity it runs at. */
static HRESULT environment(DWORD *out)
{
    if (!g_environment) {
        DWORD env = 0x10 | 1;
        if (IeConfigBool(IE_CONFIG_APP_CONTAINER))
            env |= 0x800;
        else if (IeConfigBool(IE_CONFIG_LOW))
            env |= 0x400;
        else if (IeConfigBool(IE_CONFIG_MEDIUM))
            env |= 0x200;
        else if (IeConfigBool(IE_CONFIG_HIGH))
            env |= 0x100;
        else
            return E_FAIL;
        g_environment = env;
    }
    *out = g_environment;
    return S_OK;
}

static const IE_FILE_PATH *file_path(const IE_FILE *file, DWORD env)
{
    BOOL app = FALSE;
    for (USHORT i = 0; i < file->Count; i++) {
        const IE_FILE_PATH *p = &g_ie_file_paths[file->First + i];
        if ((env | p->Environment) == p->Environment)
            return p;
        if (p->Environment & 4)
            app = TRUE;
    }
    if ((env & 4) && !app)
        return file_path(file, (env & ~6u) | 2);
    return nullptr;
}

typedef HRESULT(WINAPI *KNOWN_FOLDER_PATH)(REFKNOWNFOLDERID, DWORD, HANDLE, PWSTR *);
typedef int(WINAPI *CREATE_DIRECTORY)(HWND, LPCWSTR, const SECURITY_ATTRIBUTES *);

static FARPROC shell_proc(const char *name)
{
    static HMODULE shell;
    if (!shell)
        shell = LoadLibraryW(L"shell32.dll");
    return shell ? GetProcAddress(shell, name) : nullptr;
}

/* _EnsurePathExists: the folder the path is in is made when it is not there. */
static HRESULT ensure_parent(const WCHAR *path)
{
    WCHAR parent[MAX_PATH + 1];
    SIZE_T length = wcslen(path);
    if (length > MAX_PATH)
        return SMALL_BUFFER;
    wcscpy(parent, path);
    WCHAR *slash = nullptr;
    for (WCHAR *c = parent; *c; c++)
        if (*c == '\\')
            slash = c;
    if (!slash)
        return S_OK;
    if (slash == parent + 2 && parent[1] == ':')
        slash[1] = 0;
    else
        *slash = 0;
    if (GetFileAttributesW(parent) != INVALID_FILE_ATTRIBUTES)
        return S_OK;
    CREATE_DIRECTORY create = (CREATE_DIRECTORY)shell_proc("SHCreateDirectoryExW");
    if (!create)
        return E_FAIL;
    HRESULT hr = IeFromWin32(create(nullptr, parent, nullptr));
    return hr == (HRESULT)0x800700B7L ? S_OK : hr;
}

HRESULT WINAPI IeGetBrowserProfileDataFilePath(const GUID *id, DWORD flags, WCHAR *out, DWORD cch)
{
    HRESULT hr = E_INVALIDARG;
    const IE_FILE *file = nullptr;
    DWORD env = 0;
    if (cch < 0x104)
        goto fail;
    hr = environment(&env);
    if (hr < 0)
        goto fail;
    for (SIZE_T i = 0; i < sizeof(g_ie_files) / sizeof(g_ie_files[0]) && !file; i++)
        if (!memcmp(&g_ie_files[i].Id, id, sizeof(GUID)))
            file = &g_ie_files[i];
    hr = NOT_FOUND;
    if (!file)
        goto fail;
    if (flags & 1)
        env = (env & 0xFFFFF0FF) | 0x400;
    if (flags & 8)
        env = (env & 0xFFFFFFF8) | 2;
    const IE_FILE_PATH *path = file_path(file, env);
    if (!path)
        goto fail;
    KNOWN_FOLDER_PATH known = (KNOWN_FOLDER_PATH)shell_proc("SHGetKnownFolderPath");
    PWSTR base = nullptr;
    hr = known ? known(&path->Folder, path->FolderFlags | KF_FLAG_CREATE, nullptr, &base) : E_FAIL;
    if (hr < 0)
        goto fail;
    SIZE_T length = wcslen(base), more = wcslen(path->Path);
    if (length + (more ? more + 1 : 0) >= cch) {
        CoTaskMemFree(base);
        hr = SMALL_BUFFER;
        goto fail;
    }
    wcscpy(out, base);
    CoTaskMemFree(base);
    if (more) {
        if (length && out[length - 1] != '\\')
            wcscat(out, L"\\");
        wcscat(out, path->Path);
    }
    if (!(flags & 0x10)) {
        hr = ensure_parent(out);
        if (hr == E_ACCESSDENIED)
            hr = S_OK;
        if (hr < 0)
            goto fail;
    }
    return S_OK;
fail:
    if (out && cch)
        out[0] = 0;
    return hr;
}

/* ------------------------------------------------------------------ feature controls */

static const WCHAR *g_process_name;
static DWORD g_process_index;
static DWORD g_feature_value[sizeof(g_ie_features) / sizeof(g_ie_features[0])];
static BOOL g_feature_loaded[sizeof(g_ie_features) / sizeof(g_ie_features[0])];

/* CModuleProcessName::Init: the programs the schema knows have defaults of their own, any other takes the first. */
static void process_name(void)
{
    if (g_process_name)
        return;
    static WCHAR module[MAX_PATH + 1];
    DWORD length = GetModuleFileNameW(nullptr, module, MAX_PATH);
    module[length] = 0;
    const WCHAR *name = module;
    for (const WCHAR *c = module; *c; c++)
        if (*c == '\\' || *c == '/' || *c == ':')
            name = c + 1;
    g_process_index = 0;
    for (DWORD i = 0; i < sizeof(g_ie_process_names) / sizeof(g_ie_process_names[0]); i++)
        if (!lstrcmpiW(name, g_ie_process_names[i])) {
            g_process_index = i + 2;
            name = g_ie_process_names[i];
            break;
        }
    g_process_name = name;
}

static int find_feature(const GUID *id)
{
    for (int i = 0; i < (int)(sizeof(g_ie_features) / sizeof(g_ie_features[0])); i++)
        if (!memcmp(&g_ie_features[i].Id, id, sizeof(GUID)))
            return i;
    return -1;
}

static BOOL read_dword(HKEY key, const WCHAR *name, DWORD *value)
{
    DWORD size = sizeof(*value);
    return RegGetValueW(key, nullptr, name, RRF_RT_REG_DWORD, nullptr, value, &size) == ERROR_SUCCESS;
}

/* a boolean feature takes a dword of 0 or 1, else a string that starts with either. */
static BOOL read_bool_text(HKEY key, const WCHAR *name, DWORD *value)
{
    WCHAR text[2];
    DWORD size = sizeof(text);
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS ||
        (text[0] != '0' && text[0] != '1'))
        return FALSE;
    *value = text[0] == '1';
    return TRUE;
}

/* QueryFeatureControlPolicySetting and QueryFeatureControlPreferenceSetting: the program's value, then the one for all. */
static BOOL query_setting(HKEY root, const WCHAR *feature, BOOL boolean, BOOL policy, DWORD *out)
{
    HKEY key;
    if (!root || RegOpenKeyExW(root, feature, 0, KEY_QUERY_VALUE, &key))
        return FALSE;
    BOOL found = FALSE;
    const WCHAR *names[2] = {g_process_name, L"*"};
    for (int i = 0; i < 2 && !found; i++) {
        DWORD value = 0;
        if (read_dword(key, names[i], &value) && (!boolean || value <= 1)) {
            *out = value;
            found = TRUE;
        } else if (policy && boolean && read_bool_text(key, names[i], &value)) {
            *out = value;
            found = TRUE;
        }
    }
    RegCloseKey(key);
    return found;
}

static HKEY g_feature_roots[4];
static BOOL g_feature_roots_open;

static void open_feature_roots(void)
{
    if (g_feature_roots_open)
        return;
    static const WCHAR policies[] = L"Software\\Policies\\Microsoft\\Internet Explorer\\Main\\FeatureControl",
                       preferences[] = L"Software\\Microsoft\\Internet Explorer\\Main\\FeatureControl";
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, policies, 0, KEY_QUERY_VALUE, &g_feature_roots[0]))
        g_feature_roots[0] = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, policies, 0, KEY_QUERY_VALUE, &g_feature_roots[1]))
        g_feature_roots[1] = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, preferences, 0, KEY_QUERY_VALUE, &g_feature_roots[2]))
        g_feature_roots[2] = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, preferences, 0, KEY_QUERY_VALUE, &g_feature_roots[3]))
        g_feature_roots[3] = nullptr;
    g_feature_roots_open = TRUE;
}

static BOOL machine_only(void)
{
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
                        L"Security_HKLM_only", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS &&
           value == 1;
}

/* CFeatureArray::_LoadFeatureValue: the policies of the machine and of the user, the user, the machine, then the default. */
static DWORD load_feature(int index, BOOL machine)
{
    const IE_FEATURE *f = &g_ie_features[index];
    process_name();
    if (f->Flags & 2) {
        open_feature_roots();
        BOOL only = machine || machine_only(), boolean = (f->Flags & 1) != 0;
        DWORD value = 0;
        if (query_setting(g_feature_roots[0], f->Name, boolean, TRUE, &value) ||
            (!only && query_setting(g_feature_roots[1], f->Name, boolean, TRUE, &value)) ||
            (!only && query_setting(g_feature_roots[3], f->Name, boolean, FALSE, &value)) ||
            query_setting(g_feature_roots[2], f->Name, boolean, FALSE, &value))
            return value;
    }
    return f->Defaults[g_process_index];
}

static DWORD feature_value(int index, BOOL machine)
{
    if (!g_feature_loaded[index]) {
        g_feature_value[index] = load_feature(index, machine);
        g_feature_loaded[index] = TRUE;
    }
    return g_feature_value[index];
}

HRESULT WINAPI IeIsFeatureEnabledEx(const GUID *id, DWORD machine)
{
    if (!id)
        return E_FAIL;
    int index = find_feature(id);
    if (index < 0)
        return E_INVALIDARG;
    if (!(g_ie_features[index].Flags & 1))
        return E_FAIL;
    return feature_value(index, machine != 0) != 1;
}

HRESULT WINAPI IeIsFeatureEnabled(const GUID *id)
{
    return id ? IeIsFeatureEnabledEx(id, 0) : E_FAIL;
}

HRESULT WINAPI IeFeatureValue(const GUID *id, DWORD *value)
{
    if (!id)
        return E_FAIL;
    int index = find_feature(id);
    if (index < 0 || !value || (g_ie_features[index].Flags & 1))
        return E_INVALIDARG;
    *value = feature_value(index, FALSE);
    return S_OK;
}

/* CoInternetQueryFeatureDWORDDeprecated: three features keep a dword of their own, in their key or its Settings. */
HRESULT WINAPI IeQueryFeatureDword(const GUID *id, const WCHAR *name, DWORD *value)
{
    static const GUID known[3] = {
        {0xFDA14E96, 0x13E0, 0x4FB0, {0xBA, 0xF5, 0x58, 0x70, 0xC1, 0xB0, 0x99, 0xE4}},
        {0x428BF17B, 0x00EB, 0x4359, {0xAC, 0x87, 0x84, 0x41, 0x88, 0x17, 0x7B, 0x35}},
        {0xE833C51F, 0xD8FD, 0x4CF4, {0x87, 0x1B, 0x1B, 0x5B, 0xCB, 0x0E, 0xC3, 0x09}},
    };
    if (!id)
        return E_FAIL;
    if (memcmp(id, &known[0], sizeof(GUID)) && memcmp(id, &known[1], sizeof(GUID)) && memcmp(id, &known[2], sizeof(GUID)))
        return E_UNEXPECTED;
    int index = find_feature(id);
    if (index < 0)
        return E_INVALIDARG;
    static const WCHAR policies[] = L"Software\\Policies\\Microsoft\\Internet Explorer\\Main\\FeatureControl",
                       preferences[] = L"Software\\Microsoft\\Internet Explorer\\Main\\FeatureControl";
    HKEY roots[4] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER, HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
    const WCHAR *paths[4] = {policies, policies, preferences, preferences};
    BOOL found = FALSE;
    for (int i = 0; i < 4; i++) {
        HKEY root;
        if (RegOpenKeyExW(roots[i], paths[i], 0, KEY_READ, &root))
            continue;
        if (!found) {
            DWORD type = REG_DWORD, size = sizeof(DWORD);
            if (name) {
                HKEY feature, settings;
                if (!RegOpenKeyExW(root, g_ie_features[index].Name, 0, KEY_READ, &feature)) {
                    if (!RegOpenKeyExW(feature, L"Settings", 0, KEY_READ, &settings)) {
                        found = !RegQueryValueExW(settings, name, nullptr, &type, (BYTE *)value, &size);
                        RegCloseKey(settings);
                    }
                    RegCloseKey(feature);
                }
            } else
                found = !RegQueryValueExW(root, g_ie_features[index].Name, nullptr, &type, (BYTE *)value, &size);
        }
        RegCloseKey(root);
    }
    return S_OK;
}

/* ------------------------------------------------------------------ the keys of the policies */

typedef struct IE_POLICY_KEY {
    BOOL User;
    const WCHAR *Path;
    BOOL Loaded;
    DWORD SubKeys, Values;
} IE_POLICY_KEY;

static IE_POLICY_KEY g_policy_keys[10] = {
    {TRUE, L"Software\\Policies\\Microsoft\\Internet Explorer"},
    {TRUE, L"Software\\Policies\\Microsoft\\Internet Explorer\\Main"},
    {TRUE, L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings"},
    {TRUE, L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\Zones"},
    {TRUE, L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\ZoneMap"},
    {FALSE, L"Software\\Policies\\Microsoft\\Internet Explorer"},
    {FALSE, L"Software\\Policies\\Microsoft\\Internet Explorer\\Main"},
    {FALSE, L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings"},
    {FALSE, L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\Zones"},
    {FALSE, L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\ZoneMap"},
};

static HKEY g_reg_keys[5];
static LONG g_reg_open;

/* IERegInit: the roots the registry helpers of the browser read under. */
static void reg_init(void)
{
    if (InterlockedCompareExchange(&g_reg_open, 1, 0))
        return;
    static const struct {
        HKEY Root;
        const WCHAR *Path;
        REGSAM Access;
    } roots[5] = {
        {HKEY_LOCAL_MACHINE, L"Software\\Policies", KEY_READ}, {HKEY_CURRENT_USER, L"Software\\Policies", KEY_READ},
        {HKEY_CURRENT_USER, L"Software", KEY_READ}, {HKEY_LOCAL_MACHINE, L"Software", KEY_READ},
        {HKEY_LOCAL_MACHINE, L"Software", KEY_READ | KEY_WOW64_64KEY},
    };
    for (int i = 0; i < 5; i++)
        if (RegOpenKeyExW(roots[i].Root, roots[i].Path, 0, roots[i].Access, &g_reg_keys[i]))
            g_reg_keys[i] = nullptr;
}

void WINAPI IeRegReleaseKeys(void)
{
    if (!g_reg_open)
        return;
    for (int i = 0; i < 5; i++)
        if (g_reg_keys[i]) {
            RegCloseKey(g_reg_keys[i]);
            g_reg_keys[i] = nullptr;
        }
    g_reg_open = 0;
}

/* IERegQueryInfoKey: the longest known policy key the path starts with, its subkeys and, when it is that key, its values. */
static HRESULT policy_info(const WCHAR *path, BOOL user, DWORD *subkeys, DWORD *values)
{
    reg_init();
    if (!path)
        return E_INVALIDARG;
    SIZE_T length = wcslen(path);
    if (length >= 260)
        return E_INVALIDARG;
    int found = -1;
    for (int i = 0; i < 10 && found < 0; i++) {
        IE_POLICY_KEY *k = &g_policy_keys[i];
        SIZE_T known = wcslen(k->Path);
        if (k->User != user || length < known ||
            CompareStringW(LOCALE_INVARIANT, NORM_IGNORECASE, path, (int)known, k->Path, (int)known) != CSTR_EQUAL)
            continue;
        if (!k->Loaded) {
            HKEY key = nullptr;
            LONG status = RegOpenKeyExW(user ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE, k->Path, 0, KEY_QUERY_VALUE, &key);
            if (status == ERROR_FILE_NOT_FOUND ||
                (!status && !RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &k->SubKeys, nullptr, nullptr, &k->Values,
                                              nullptr, nullptr, nullptr, nullptr)))
                k->Loaded = TRUE;
            if (key)
                RegCloseKey(key);
            if (!k->Loaded)
                continue;
        }
        if (length == known || !k->SubKeys)
            found = i;
    }
    if (found < 0)
        return E_FAIL;
    if (subkeys)
        *subkeys = g_policy_keys[found].SubKeys;
    if (values)
        *values = length == wcslen(g_policy_keys[found].Path) ? g_policy_keys[found].Values : 0;
    return S_OK;
}

static BOOL policy_present(const WCHAR *path, DWORD user, DWORD what)
{
    DWORD subkeys = 0, values = 0;
    DWORD *s = (what & 1) ? &subkeys : nullptr, *v = (what & 2) ? &values : nullptr;
    if (policy_info(path, user != 0, s, v) < 0)
        return TRUE;
    if (s && v)
        return subkeys || values;
    if (s)
        return subkeys != 0;
    if (v)
        return values != 0;
    return TRUE;
}

BOOL WINAPI IeIsPolicyKeyPresentA(const char *path, DWORD user, DWORD what)
{
    WCHAR wide[264];
    wide[0] = 0;
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wide, 260))
        return FALSE;
    return policy_present(wide, user, what);
}

/* ------------------------------------------------------------------ compatibility logging */

static const GUID g_compat_logging = {0x154AE362, 0xFA78, 0x4B6F, {0x87, 0xDD, 0xDD, 0xF9, 0x45, 0x06, 0x3E, 0xBF}};
static LONG g_logging;
static HANDLE g_event_log;

BOOL WINAPI IeCompatLoggingEnabled(void)
{
    if (g_logging == 1)
        return FALSE;
    if (!g_logging) {
        if (IeIsFeatureEnabled(&g_compat_logging) != S_OK)
            InterlockedCompareExchange(&g_logging, 1, 0);
        else {
            HANDLE log = RegisterEventSourceW(nullptr, L"Internet Explorer");
            if (log && InterlockedCompareExchangePointer(&g_event_log, log, nullptr)) {
                DeregisterEventSource(log);
                log = nullptr;
            }
            if (InterlockedCompareExchange(&g_logging, 2, 0) == 1 && log) {
                DeregisterEventSource(log);
                InterlockedExchangePointer(&g_event_log, nullptr);
            }
        }
    }
    return g_logging == 2;
}

static WCHAR *html_encode(const WCHAR *text)
{
    SIZE_T length = 1;
    for (const WCHAR *c = text; *c; c++)
        length += *c == '"' ? 6 : *c == '&' || *c == '\'' ? 5 : *c == '<' || *c == '>' ? 4 : 1;
    WCHAR *out = CoTaskMemAlloc(length * sizeof(WCHAR)), *at = out;
    if (!out)
        return nullptr;
    for (const WCHAR *c = text; *c; c++) {
        const WCHAR *put = *c == '"' ? L"&quot;" : *c == '&' ? L"&amp;" : *c == '\'' ? L"&#39;" : *c == '<' ? L"&lt;" :
                           *c == '>' ? L"&gt;" : nullptr;
        if (put)
            for (; *put; put++)
                *at++ = *put;
        else
            *at++ = *c;
    }
    *at = 0;
    return out;
}

static SIZE_T xml_size(const WCHAR *name, const WCHAR *value)
{
    if (!name || !*name)
        return 0;
    return wcslen(value ? value : L"") + 2 * wcslen(name) + 5;
}

static void xml_append(WCHAR *out, SIZE_T room, const WCHAR *name, const WCHAR *value)
{
    if (!name || !*name)
        return;
    const WCHAR *parts[] = {L"<", name, L">", value ? value : L"", L"</", name, L">"};
    SIZE_T at = wcslen(out);
    for (int i = 0; i < 7; i++)
        for (const WCHAR *c = parts[i]; *c && at + 1 < room; c++)
            out[at++] = *c;
    out[at] = 0;
}

HRESULT WINAPI IeCompatLogEvent(DWORD id, const WCHAR *code, const WCHAR *url, const WCHAR *zone, DWORD count,
                                const WCHAR **names, const WCHAR **values)
{
    if (!IeCompatLoggingEnabled())
        return S_FALSE;
    if (!zone && url && *url)
        return E_FAIL;
    HRESULT hr = S_OK;
    WCHAR *path = html_encode(url ? url : L""), **encoded = nullptr, *raw = nullptr;
    if (!path)
        return E_OUTOFMEMORY;
    if (count) {
        encoded = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, count * sizeof(WCHAR *));
        if (!encoded)
            hr = E_OUTOFMEMORY;
        for (DWORD i = 0; hr >= 0 && values && i < count; i++)
            if (!(encoded[i] = html_encode(values[i] ? values[i] : L"")))
                hr = E_OUTOFMEMORY;
    }
    if (hr >= 0) {
        SIZE_T room = xml_size(L"UrlPath", path) + xml_size(L"MitigationCode", code) + xml_size(L"UrlZone", zone) + 1;
        for (DWORD i = 0; names && i < count; i++)
            room += xml_size(names[i], encoded ? encoded[i] : nullptr);
        raw = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, room * sizeof(WCHAR));
        if (!raw)
            hr = E_OUTOFMEMORY;
        else {
            xml_append(raw, room, L"MitigationCode", code);
            xml_append(raw, room, L"UrlPath", path);
            xml_append(raw, room, L"UrlZone", zone);
            for (DWORD i = 0; names && i < count; i++)
                xml_append(raw, room, names[i], encoded ? encoded[i] : nullptr);
            LPCWSTR strings[1] = {L""};
            if (!ReportEventW(g_event_log, EVENTLOG_ERROR_TYPE_, 0, id, nullptr, 1, (DWORD)(room * sizeof(WCHAR)), strings,
                              raw))
                hr = IeFromWin32((LONG)GetLastError());
        }
    }
    HeapFree(GetProcessHeap(), 0, raw);
    CoTaskMemFree(path);
    for (DWORD i = 0; encoded && i < count; i++)
        CoTaskMemFree(encoded[i]);
    HeapFree(GetProcessHeap(), 0, encoded);
    return hr;
}

/* ------------------------------------------------------------------ brokers and mime types */

HRESULT WINAPI IeCoCreateUserBroker(void **broker)
{
  if (!broker) {
    return E_POINTER;
  }

  *broker = nullptr;
  static const GUID clsid_user_broker = {
    0xE2F2C066, 0x8AC3, 0x4D40,
    {0x88, 0xCC, 0x4D, 0xC2, 0xA9, 0x85, 0xE5, 0x46}
  };
  static const GUID iid_unknown = {
    0x00000000, 0x0000, 0x0000,
    {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}
  };

  HRESULT hr = CoCreateInstance(
    &clsid_user_broker, nullptr, CLSCTX_LOCAL_SERVER, &iid_unknown, broker
  );
  if (SUCCEEDED(hr)) {
    return hr;
  }

  return HRESULT_FROM_WIN32(ERROR_BAD_CONFIGURATION_);
}

HRESULT WINAPI IeGetBrowserElevationBroker(
  const GUID *clsid,
  const GUID *iid,
  void **out
) {
  (void)clsid;
  (void)iid;
  if (out)
    *out = nullptr;
  return E_FAIL;
}

/* FastMimeGetFileExtension: the extensions of the common types, matched as written up to a parameter. */
BOOL WINAPI FastMimeGetFileExtension(const char *type, DWORD length, char *extension, DWORD size, DWORD *flag)
{
    DWORD used = 0;
    while (used < length && type[used] != ';')
        used++;
  for (SIZE_T i = 0; i < sizeof(g_ie_mime) / sizeof(g_ie_mime[0]); i++) {
    const IE_MIME *m = &g_ie_mime[i];
    if (m->Length == used && !memcmp(type, m->Type, used) &&
        size >= m->ExtensionSize) {
      *flag = m->Flag;
      memcpy(extension, m->Extension, m->ExtensionSize);
      return TRUE;
    }
  }
  return FALSE;
}

void IeResetFeatureCache(void)
{
  memset(g_feature_loaded, 0, sizeof(g_feature_loaded));
  for (int i = 0; i < 4; i++) {
    if (g_feature_roots[i]) {
      RegCloseKey(g_feature_roots[i]);
      g_feature_roots[i] = nullptr;
    }
  }
  g_feature_roots_open = FALSE;
}

typedef struct IE_KNOWN_MIME {
  LPCWSTR Type;
  DWORD Length;
} IE_KNOWN_MIME;

static const IE_KNOWN_MIME g_fast_mime_known[15] = {
  {L"image/gif", 9},
  {L"image/jpeg", 10},
  {L"image/png", 9},
  {L"application/x-javascript", 24},
  {L"application/javascript", 22},
  {L"text/javascript", 15},
  {L"text/html", 9},
  {L"text/css", 8},
  {L"text/xml", 8},
  {L"text/plain", 10},
  {L"application/x-shockwave-flash", 29},
  {L"image/x-icon", 12},
  {L"application/xml", 15},
  {L"application/json", 16},
  {L"application/zip", 15},
};

static volatile BYTE g_fast_mime_disabled[15];

LPCWSTR WINAPI FastMimeLookupKnownType(LPCWSTR mime_type)
{
  if (!mime_type) {
    return nullptr;
  }

  for (DWORD i = 0; i < RTL_NUMBER_OF(g_fast_mime_known); i++) {
    if (g_fast_mime_known[i].Type == mime_type) {
      return g_fast_mime_known[i].Type;
    }
  }

  DWORD len = 0;
  while (mime_type[len] && mime_type[len] != L';') {
    len++;
  }

  for (DWORD i = 0; i < RTL_NUMBER_OF(g_fast_mime_known); i++) {
    if (g_fast_mime_known[i].Length == len &&
        !memcmp(mime_type, g_fast_mime_known[i].Type, len * sizeof(WCHAR))) {
      return g_fast_mime_known[i].Type;
    }
  }

  return nullptr;
}

BOOLEAN WINAPI FastMimeGetIsMimeFilterEnabled(LPCWSTR known_type)
{
  if (!known_type) {
    return TRUE;
  }

  for (DWORD i = 0; i < RTL_NUMBER_OF(g_fast_mime_known); i++) {
    if (g_fast_mime_known[i].Type == known_type) {
      return g_fast_mime_disabled[i] == 0;
    }
  }

  return TRUE;
}

void WINAPI FastMimeSetIsMimeFilterEnabled(LPCWSTR known_type, BOOLEAN enabled)
{
  if (!known_type) {
    return;
  }

  for (DWORD i = 0; i < RTL_NUMBER_OF(g_fast_mime_known); i++) {
    if (g_fast_mime_known[i].Type == known_type) {
      g_fast_mime_disabled[i] = enabled ? 0 : 1;
      return;
    }
  }
}

static SRWLOCK g_idn_lock = SRWLOCK_INIT;
static DWORD g_idn_settings = (DWORD)-1;

DWORD WINAPI GetIDNSettingsForIE(void)
{
  AcquireSRWLockShared(&g_idn_lock);
  DWORD cached = g_idn_settings;
  ReleaseSRWLockShared(&g_idn_lock);
  if (cached != (DWORD)-1) {
    return cached;
  }

  DWORD val = 1;
  DWORD size = sizeof(val);
  static const WCHAR key_path[] =
    L"Software\\Microsoft\\Internet Explorer\\International";
  if (RegGetValueW(
        HKEY_CURRENT_USER, key_path, L"IDNDisplayMode",
        RRF_RT_REG_DWORD, nullptr, &val, &size
      ) != ERROR_SUCCESS) {
    size = sizeof(val);
    if (RegGetValueW(
          HKEY_LOCAL_MACHINE, key_path, L"IDNDisplayMode",
          RRF_RT_REG_DWORD, nullptr, &val, &size
        ) != ERROR_SUCCESS) {
      val = 1;
    }
  }

  AcquireSRWLockExclusive(&g_idn_lock);
  g_idn_settings = val;
  ReleaseSRWLockExclusive(&g_idn_lock);
  return val;
}

void WINAPI ResetIDNLanguageData(void)
{
  AcquireSRWLockExclusive(&g_idn_lock);
  g_idn_settings = (DWORD)-1;
  ReleaseSRWLockExclusive(&g_idn_lock);
}

static void *volatile g_frame_util_exports;
static void *volatile g_tab_window_exports;
static HMODULE volatile g_process_module;

void *WINAPI IEGetFrameUtilExports(void)
{
  return g_frame_util_exports;
}

void *WINAPI IEGetTabWindowExports(void)
{
  return g_tab_window_exports;
}

HMODULE WINAPI IEGetProcessModule(void)
{
  HMODULE mod = g_process_module;
  if (!mod) {
    mod = GetModuleHandleW(nullptr);
    InterlockedCompareExchangePointer(
      (void *volatile *)&g_process_module, mod, nullptr
    );
  }
  return mod;
}

HRESULT WINAPI ImpersonateUser(HANDLE token)
{
  if (!token) {
    return E_INVALIDARG;
  }

  if (!ImpersonateLoggedOnUser(token)) {
    return IeFromWin32((LONG)GetLastError());
  }

  return S_OK;
}

HRESULT WINAPI RevertImpersonate(void)
{
  if (!RevertToSelf()) {
    return IeFromWin32((LONG)GetLastError());
  }

  return S_OK;
}

HRESULT WINAPI ResetIEExtensibility(void)
{
  LONG st = RegDeleteTreeW(
    HKEY_CURRENT_USER,
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Ext\\Settings"
  );
  if (st != ERROR_SUCCESS && st != ERROR_FILE_NOT_FOUND) {
    return IeFromWin32(st);
  }

  return S_OK;
}

HRESULT WINAPI ResetIERegistrySettings(
  DWORD flags,
  DWORD reserved1,
  DWORD reserved2,
  DWORD reserved3,
  void *callback
) {
  (void)reserved1;
  (void)reserved2;
  (void)reserved3;
  (void)callback;

  IeRegReleaseKeys();
  ResetIDNLanguageData();
  IeResetFeatureCache();

  if (flags & 1) {
    ResetIEExtensibility();
  }

  return S_OK;
}

HRESULT WINAPI OutOfProcessExceptionEventCallback(
  PVOID context,
  const void *exc_info,
  BOOL *claim_ownership,
  PWSTR event_name,
  PDWORD size,
  PDWORD sig_count
) {
  (void)context;
  (void)event_name;
  (void)size;

  if (!exc_info || !claim_ownership) {
    return E_INVALIDARG;
  }

  *claim_ownership = FALSE;
  if (sig_count) {
    *sig_count = 0;
  }
  return S_OK;
}

HRESULT WINAPI OutOfProcessExceptionEventDebuggerLaunchCallback(
  PVOID context,
  const void *exc_info,
  BOOL *is_custom_debugger,
  PWSTR debugger_launch,
  PDWORD size,
  BOOL *is_autolaunch
) {
  (void)context;
  (void)exc_info;
  (void)debugger_launch;
  (void)size;
  (void)is_autolaunch;

  if (!is_custom_debugger) {
    return E_INVALIDARG;
  }

  *is_custom_debugger = FALSE;
  return S_OK;
}

static HRESULT copy_wer_str(LPCWSTR src, PWSTR dst, PDWORD cch)
{
  if (!cch) {
    return E_INVALIDARG;
  }

  DWORD need = (DWORD)wcslen(src) + 1;
  if (!dst || *cch < need) {
    *cch = need;
    return SMALL_BUFFER;
  }

  memcpy(dst, src, need * sizeof(WCHAR));
  *cch = need;
  return S_OK;
}

HRESULT WINAPI OutOfProcessExceptionEventSignatureCallback(
  PVOID context,
  const void *exc_info,
  DWORD index,
  PWSTR name,
  PDWORD name_size,
  PWSTR value,
  PDWORD value_size
) {
  (void)context;
  (void)exc_info;

  static const LPCWSTR names[6] = {
    L"Package Full Name",
    L"Application Name",
    L"Application Version",
    L"Application Timestamp",
    L"Hang Signature",
    L"Hang Type",
  };

  if (index >= RTL_NUMBER_OF(names)) {
    return E_FAIL;
  }

  HRESULT hr = copy_wer_str(names[index], name, name_size);
  if (FAILED(hr)) {
    return hr;
  }

  return copy_wer_str(L"", value, value_size);
}

HRESULT WINAPI RetiredOrdinal(void)
{
  return S_OK;
}

BOOL WINAPI IeIsPolicyKeyPresentW(LPCWSTR path, DWORD user, DWORD what)
{
  if (!path) {
    return FALSE;
  }

  return policy_present(path, user, what);
}

static LONG volatile g_policy_notified;

DWORD WINAPI IeRegGetPolicyNotificationState(void)
{
  return (DWORD)g_policy_notified;
}

HRESULT WINAPI IeRegNotifyPolicyChange(void)
{
  InterlockedExchange(&g_policy_notified, 1);
  return S_OK;
}

BOOL WINAPI IeIsProtectedModeProcess(void)
{
  const IE_PROCESS *state = process_state();
  return state->Low || state->AppContainer;
}

HRESULT WINAPI IeRegGetDw(DWORD id, DWORD *out)
{
  if (!out) {
    return E_INVALIDARG;
  }

  *out = 0;
  if (id >= 0x53) {
    return E_INVALIDARG;
  }

  return S_OK;
}

static DWORD volatile g_thread_tls_index = TLS_OUT_OF_INDEXES;

void WINAPI IeSetThreadInstanceTlsIndex(DWORD index)
{
  g_thread_tls_index = index;
}

HRESULT WINAPI IeSetThreadInstance(IUnknown *obj)
{
  DWORD idx = g_thread_tls_index;
  if (idx == TLS_OUT_OF_INDEXES) {
    return E_FAIL;
  }

  return TlsSetValue(idx, obj) ? S_OK : E_FAIL;
}

HRESULT WINAPI IeGetThreadInstance(IUnknown **out)
{
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  DWORD idx = g_thread_tls_index;
  if (idx == TLS_OUT_OF_INDEXES) {
    return E_NOINTERFACE;
  }

  IUnknown *obj = (IUnknown *)TlsGetValue(idx);
  if (!obj) {
    return E_NOINTERFACE;
  }

  obj->lpVtbl->AddRef(obj);
  *out = obj;
  return S_OK;
}

BOOLEAN WINAPI IeIsInPrivateProcess(void)
{
  if (IeConfigBool(0x10000019u)) {
    return IeConfigBool(0x20000002u);
  }

  return IeConfigDword(IE_CONFIG_PROCESS_KIND) == 3;
}

BOOLEAN WINAPI IeIsProcessUsingPrivateComponents(void)
{
  return IeConfigDword(IE_CONFIG_PROCESS_KIND) != 2;
}

BOOLEAN WINAPI IeIsAppContainerProcess(void)
{
  return IeConfigBool(IE_CONFIG_APP_CONTAINER) || IeConfigBool(0x20000002u);
}

BOOLEAN WINAPI IeIsEdgeMode(void)
{
  return IeConfigBool(0x1000004Fu);
}
