#include "iertutil_private.h"
#include "iertutil_settings.h"

#define NOT_FOUND ((HRESULT)0x80070002L)
#define SMALL_BUFFER ((HRESULT)0x8007007AL)
#define MORE_DATA ((HRESULT)0x800700EAL)
#define TYPE_MISMATCH ((HRESULT)0x8007065DL)
#define VALUE_CCH 260

/* the logical hives in the order they are asked: the policies of the machine and of the user, the user, the machine. */
static const BYTE g_hive_bit[4] = {0x10, 0x08, 0x02, 0x04};
static const BYTE g_hive_logical[4] = {3, 2, 0, 1};
static const DWORD g_hive_filter[4] = {8, 8, 0, 0};

HRESULT IeFromWin32(LONG status)
{
    return status > 0 ? (HRESULT)((status & 0xFFFF) | 0x80070000) : (HRESULT)status;
}

static const IE_VALUE *find_entry(const IE_VALUE *table, SIZE_T count, const GUID *id)
{
    for (SIZE_T i = 0; i < count; i++)
        if (!memcmp(&table[i].Id, id, sizeof(GUID)))
            return &table[i];
    return nullptr;
}

static const IE_VALUE *find_value(const GUID *id)
{
    return find_entry(g_ie_values, sizeof(g_ie_values) / sizeof(g_ie_values[0]), id);
}

static BYTE entry_type(const IE_VALUE *v)
{
    return (BYTE)v->Word;
}

static DWORD entry_flags(const IE_VALUE *v)
{
    return v->Word >> 8;
}

/* the registry type of a setting type: the kinds of boolean and number are dwords, the rest by their kind. */
static int reg_type(int type)
{
    switch (type) {
    case 0: case 1: case 7: case 8:
        return REG_DWORD;
    case 2: case 9:
        return REG_SZ;
    case 3:
        return REG_EXPAND_SZ;
    case 4: case 10:
        return REG_MULTI_SZ;
    case 5: case 6: case 11: case 12:
        return REG_BINARY;
    }
    return -1;
}

static BOOL equal_type(DWORD stored, int type)
{
    if (stored == REG_EXPAND_SZ)
        return type == 2 || type == 9;
    return (int)stored == reg_type(type);
}

/* the platforms a default is given for: the version and the bitness of windows, then its device family. */
static DWORD platform(HRESULT *status)
{
    static DWORD mask;
    static HRESULT failure;
    if (!mask) {
        DWORD m = 0x100;
        OSVERSIONINFOEXW version = {sizeof(version)};
        BOOL wow64 = FALSE;
        IsWow64Process(GetCurrentProcess(), &wow64);
        if (!GetVersionExW((OSVERSIONINFOW *)&version) || version.dwMajorVersion < 6) {
            failure = E_FAIL;
        } else {
            if (version.dwMajorVersion > 6 || (version.dwMinorVersion != 1 && version.dwMinorVersion != 2))
                m = 0x4000;
            else
                m = version.dwMinorVersion == 1 ? 0x100 : 0x800;
            if (version.wProductType != VER_NT_WORKSTATION)
                m *= 4;
            else if (!wow64)
                m *= 2;
        }
        mask = m | 0x1000000;
    }
    *status = failure;
    return mask;
}

static const IE_DEFAULT *hive_default(const IE_VALUE *v, int hive, BOOL every_path)
{
    HRESULT status;
    DWORD plat = platform(&status);
    if (status < 0)
        return nullptr;
    for (USHORT p = 0; p < v->PathCount; p++) {
        const IE_PATH *path = &g_ie_paths[v->FirstPath + p];
        if (!(path->Hives & g_hive_bit[hive]) || !path->DefaultCount)
            continue;
        for (USHORT d = 0; d < path->DefaultCount; d++) {
            const IE_DEFAULT *def = &g_ie_defaults[path->FirstDefault + d];
            DWORD both = def->Mask & plat;
            if ((both & 0xFF000000) && (both & 0xFFFFFF))
                return def;
        }
        if (!every_path)
            break;
    }
    return nullptr;
}

static HRESULT expand_in_place(WCHAR *text, DWORD bytes, DWORD *needed)
{
  if (bytes < 2) {
    return E_UNEXPECTED;
  }

  WCHAR stack_copy[VALUE_CCH];
  WCHAR *copy = stack_copy;
  if (bytes > sizeof(stack_copy)) {
    copy = HeapAlloc(GetProcessHeap(), 0, bytes);
    if (!copy) {
      return E_OUTOFMEMORY;
    }
  }

  HRESULT hr = S_OK;
  DWORD length = ExpandEnvironmentStringsW(text, copy, bytes / 2);
  if (!length) {
    hr = IeFromWin32((LONG)GetLastError());
  }
  else if (length > bytes / 2) {
    if (needed) {
      *needed = length * 2;
    }
    hr = SMALL_BUFFER;
  }
  else {
    memcpy(text, copy, length * sizeof(WCHAR));
  }

  if (copy != stack_copy) {
    HeapFree(GetProcessHeap(), 0, copy);
  }
  return hr;
}

static WCHAR *utf8_to_wide(const char *text, DWORD *bytes)
{
    int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    WCHAR *out = length > 0 ? HeapAlloc(GetProcessHeap(), 0, length * sizeof(WCHAR)) : nullptr;
    if (out)
        MultiByteToWideChar(CP_UTF8, 0, text, -1, out, length);
    *bytes = (DWORD)length * sizeof(WCHAR);
    return out;
}

/* _GetInHiveDefaultValue: the default of the first path of the hive that has one for this platform. */
static HRESULT in_hive_default(const IE_VALUE *v, BOOL expand, int hive, void *buffer, DWORD size, BYTE **alloc,
                               DWORD *bytes)
{
    HRESULT status;
    platform(&status);
    if (status < 0)
        return status;
    switch (entry_type(v)) {
    case 0: case 1: case 8: {
        if (!buffer)
            return S_OK;
        if (size != 4)
            return MORE_DATA;
        const IE_DEFAULT *def = hive_default(v, hive, TRUE);
        if (!def)
            return NOT_FOUND;
        *(DWORD *)buffer = def->Number;
        return S_OK;
    }
    case 2: case 3: case 9: {
        const IE_DEFAULT *def = hive_default(v, hive, TRUE);
        if (!def)
            return NOT_FOUND;
        if (!def->Data)
            return E_FAIL;
        if (buffer) {
            if (!MultiByteToWideChar(CP_UTF8, 0, def->Data, -1, buffer, size / 2))
                return MORE_DATA;
            return expand ? expand_in_place(buffer, size, nullptr) : S_OK;
        }
        DWORD length = 0;
        WCHAR *text = utf8_to_wide(def->Data, &length);
        if (!text)
            return E_OUTOFMEMORY;
        if (!alloc) {
            HeapFree(GetProcessHeap(), 0, text);
            if (bytes)
                *bytes = length;
            return S_OK;
        }
        if (expand) {
            DWORD needed = 0;
            HRESULT hr = expand_in_place(text, length, &needed);
            if (hr == SMALL_BUFFER) {
                WCHAR *grown = HeapReAlloc(GetProcessHeap(), 0, text, needed);
                if (!grown) {
                    HeapFree(GetProcessHeap(), 0, text);
                    return E_OUTOFMEMORY;
                }
                text = grown;
                length = needed;
                hr = expand_in_place(text, length, &needed);
            }
            if (hr < 0) {
                HeapFree(GetProcessHeap(), 0, text);
                return hr;
            }
        }
        *alloc = (BYTE *)text;
        if (bytes)
            *bytes = length;
        return S_OK;
    }
    case 5: case 11: {
        const IE_DEFAULT *def = hive_default(v, hive, FALSE);
        if (!def)
            return NOT_FOUND;
        if (buffer) {
            if (size < def->Size)
                return MORE_DATA;
            memcpy(buffer, def->Data, def->Size);
        } else if (alloc) {
            BYTE *copy = HeapAlloc(GetProcessHeap(), 0, def->Size ? def->Size : 1);
            if (!copy)
                return E_OUTOFMEMORY;
            memcpy(copy, def->Data, def->Size);
            *alloc = copy;
            if (bytes)
                *bytes = def->Size;
        } else if (bytes)
            *bytes = def->Size;
        return S_OK;
    }
    }
    return S_OK;
}

static HRESULT default_value(const IE_VALUE *v, BOOL expand, void *buffer, DWORD size, BYTE **alloc, DWORD *bytes)
{
    HRESULT hr = NOT_FOUND;
    for (int hive = 0; hive < 4; hive++) {
        hr = in_hive_default(v, expand, hive, buffer, size, alloc, bytes);
        if (hr >= 0)
            break;
    }
    return hr;
}

static BOOL put(WCHAR *out, SIZE_T *at, const WCHAR *text, SIZE_T length)
{
    if (*at + length >= VALUE_CCH)
        return FALSE;
    memcpy(out + *at, text, length * sizeof(WCHAR));
    *at += length;
    out[*at] = 0;
    return TRUE;
}

/* FormatStringAndSplitW: the macros of the browser profile and the %s of the caller put in, split at "!" into key and value. */
static HRESULT format_path(const char *format, WCHAR *key, WCHAR *value, DWORD argc, const WCHAR *const *argv)
{
    static const struct {
        const WCHAR *Name, *Text;
    } macros[] = {
        {L"%BrowserAppProfile%", L"Internet Explorer"},
        {L"%BrowserAppProfile_InternetSettings%", L"Windows\\CurrentVersion\\Internet Settings"},
        {L"%IEProfile%", L"Internet Explorer"},
        {L"%IEProfile_InternetSettings%", L"Windows\\CurrentVersion\\Internet Settings"},
    };
  WCHAR stack_text[VALUE_CCH];
  WCHAR *text = stack_text;
  int converted = MultiByteToWideChar(
    CP_UTF8, 0, format, -1, stack_text, VALUE_CCH
  );
  if (!converted) {
    DWORD length = 0;
    text = utf8_to_wide(format, &length);
    if (!text) {
      return E_OUTOFMEMORY;
    }
  }
    HRESULT hr = S_OK;
    WCHAR *out = key;
    SIZE_T at = 0, used = 0;
    BOOL split = FALSE;
    key[0] = value[0] = 0;
    for (const WCHAR *c = text; *c && hr >= 0; c++) {
        if (*c == '!') {
            if (split) {
                hr = E_INVALIDARG;
                break;
            }
            split = TRUE;
            out = value;
            at = 0;
        } else if (*c != '%') {
            if (!put(out, &at, c, 1))
                hr = SMALL_BUFFER;
        } else if (c[1] == 's') {
            if (used >= argc || !argv[used])
                hr = E_INVALIDARG;
            else if (!put(out, &at, argv[used], wcslen(argv[used])))
                hr = SMALL_BUFFER;
            used++;
            c++;
        } else if (c[1] == '%') {
            if (!put(out, &at, L"%", 1))
                hr = SMALL_BUFFER;
            c++;
        } else {
            SIZE_T m = 0, count = sizeof(macros) / sizeof(macros[0]);
            for (; m < count; m++)
                if (!wcsncmp(c, macros[m].Name, wcslen(macros[m].Name)))
                    break;
            if (m == count) {
                hr = E_INVALIDARG;
                break;
            }
            if (!put(out, &at, macros[m].Text, wcslen(macros[m].Text)))
                hr = SMALL_BUFFER;
            c += wcslen(macros[m].Name) - 1;
        }
    }
  if (text != stack_text) {
    HeapFree(GetProcessHeap(), 0, text);
  }
  if (hr < 0) {
    key[0] = 0;
  }
  return hr;
}

/* the key a path is under: below Software\Microsoft or its policies for a logical path, else named from its root. */
static HRESULT path_root(const WCHAR *key, BYTE hives, int hive, HKEY *root, WCHAR *subkey)
{
    SIZE_T at = 0;
    subkey[0] = 0;
    if (hives & 1) {
        int logical = g_hive_logical[hive];
        *root = logical == 0 || logical == 2 ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
        const WCHAR *prefix = logical < 2 ? L"Software\\Microsoft\\" : L"Software\\Policies\\Microsoft\\";
        if (!put(subkey, &at, prefix, wcslen(prefix)) || !put(subkey, &at, key, wcslen(key)))
            return SMALL_BUFFER;
        return S_OK;
    }
    if (!_wcsnicmp(key, L"HKCU", 4))
        *root = HKEY_CURRENT_USER;
    else if (!_wcsnicmp(key, L"HKLM", 4))
        *root = HKEY_LOCAL_MACHINE;
    else if (!_wcsnicmp(key, L"HKCR", 4))
        *root = HKEY_CLASSES_ROOT;
    else
        return E_INVALIDARG;
    if (wcslen(key) <= 5)
        return E_INVALIDARG;
    return put(subkey, &at, key + 5, wcslen(key + 5)) ? S_OK : SMALL_BUFFER;
}

/* CRegistryKey::QueryValue: a boolean is read from a dword or from yes, true, 1, no, false or 0. */
static HRESULT query_value(HKEY key, const WCHAR *name, int type, BOOL expand, void *buffer, DWORD size)
{
    DWORD stored = 0;
    if (type == IE_TYPE_BOOL) {
        WCHAR data[264];
        DWORD bytes = 520;
        HRESULT hr = IeFromWin32(RegQueryValueExW(key, name, nullptr, &stored, (BYTE *)data, &bytes));
        if (hr < 0)
            return hr;
        DWORD result = 0;
        if (stored == REG_DWORD)
            result = *(DWORD *)data != 0;
        else if (stored != REG_SZ)
            return TYPE_MISMATCH;
        else {
            DWORD chars = bytes / 2;
            if (!chars)
                data[0] = 0;
            else if (data[chars - 1]) {
                if (chars + 1 > 260)
                    return MORE_DATA;
                data[chars] = 0;
            }
            static const WCHAR *const yes[] = {L"yes", L"true", L"1"}, *const no[] = {L"no", L"false", L"0"};
            BOOL known = FALSE;
            for (int i = 0; i < 3 && !known; i++) {
                if (CompareStringW(LOCALE_INVARIANT, NORM_IGNORECASE, yes[i], -1, data, -1) == CSTR_EQUAL)
                    result = 1, known = TRUE;
                else if (CompareStringW(LOCALE_INVARIANT, NORM_IGNORECASE, no[i], -1, data, -1) == CSTR_EQUAL)
                    known = TRUE;
            }
            if (!known)
                return TYPE_MISMATCH;
        }
        memcpy(buffer, &result, size < 4 ? size : 4);
        return S_OK;
    }
    DWORD bytes = size;
    HRESULT hr = IeFromWin32(RegQueryValueExW(key, name, nullptr, &stored, buffer, &bytes));
    if (hr < 0)
        return hr;
    if (!equal_type(stored, type))
        return stored == REG_BINARY && (type == 1 || type == 8) && bytes == 4 ? S_OK : TYPE_MISMATCH;
    WCHAR *text = buffer;
    DWORD chars = bytes / 2, room = size / 2;
    if (stored == REG_SZ || stored == REG_EXPAND_SZ) {
        if (!chars) {
            if (!room)
                return MORE_DATA;
            text[0] = 0;
        } else if (text[chars - 1]) {
            if (chars + 1 > room)
                return MORE_DATA;
            text[chars] = 0;
        }
        return expand ? expand_in_place(text, size, nullptr) : S_OK;
    }
    if (stored == REG_MULTI_SZ) {
        if (!chars) {
            if (!room)
                return MORE_DATA;
            text[0] = 0;
        } else if (text[chars - 1]) {
            if (chars + 2 > room)
                return MORE_DATA;
            text[chars] = text[chars + 1] = 0;
        } else if (chars >= 2 && text[chars - 2]) {
            if (chars + 1 > room)
                return MORE_DATA;
            text[chars] = 0;
        }
    }
    return S_OK;
}

static HRESULT query_alloc(HKEY key, const WCHAR *name, int type, BOOL expand, BYTE **alloc, DWORD *bytes)
{
    DWORD size = 0, stored = 0;
    HRESULT hr = IeFromWin32(RegQueryValueExW(key, name, nullptr, nullptr, nullptr, &size));
    if (hr < 0)
        return hr;
    BYTE *data = HeapAlloc(GetProcessHeap(), 0, size ? size : 1);
    if (!data)
        return E_OUTOFMEMORY;
    DWORD read = size;
    hr = IeFromWin32(RegQueryValueExW(key, name, nullptr, &stored, data, &read));
    if (hr >= 0 && !equal_type(stored, type))
        hr = TYPE_MISMATCH;
    if (hr >= 0 && (stored == REG_SZ || stored == REG_EXPAND_SZ || stored == REG_MULTI_SZ) &&
        (read < 2 || ((WCHAR *)data)[read / 2 - 1]))
        hr = SMALL_BUFFER;
    if (hr >= 0 && (stored == REG_SZ || stored == REG_EXPAND_SZ) && expand) {
        DWORD needed = 0;
        hr = expand_in_place((WCHAR *)data, size, &needed);
        if (hr == SMALL_BUFFER) {
            BYTE *grown = HeapReAlloc(GetProcessHeap(), 0, data, needed);
            hr = grown ? expand_in_place((WCHAR *)grown, needed, &needed) : E_OUTOFMEMORY;
            if (grown) {
                data = grown;
                size = needed;
            }
        }
    }
    if (hr < 0) {
        HeapFree(GetProcessHeap(), 0, data);
        return hr;
    }
    *alloc = data;
    *bytes = size;
    return S_OK;
}

/* _GetValueFromPhysicalStore: one hive, the first of the paths of the value that is in it. */
static HRESULT hive_value(const IE_VALUE *v, int hive, int type, BOOL expand, void *buffer, DWORD size, BYTE **alloc,
                          DWORD *bytes, DWORD argc, const WCHAR *const *argv)
{
    if (g_hive_filter[hive] && !(entry_flags(v) & g_hive_filter[hive]))
        return NOT_FOUND;
    const IE_PATH *path = nullptr;
    for (USHORT p = 0; p < v->PathCount && !path; p++)
        if (g_ie_paths[v->FirstPath + p].Hives & g_hive_bit[hive])
            path = &g_ie_paths[v->FirstPath + p];
    if (!path)
        return NOT_FOUND;
    WCHAR key_name[VALUE_CCH], value_name[VALUE_CCH], subkey[VALUE_CCH];
    HRESULT hr = format_path(path->Format, key_name, value_name, argc, argv);
    if (hr < 0)
        return hr;
    HKEY root, key;
    hr = path_root(key_name, path->Hives, hive, &root, subkey);
    if (hr < 0)
        return hr;
    hr = IeFromWin32(RegOpenKeyExW(root, subkey, 0, KEY_QUERY_VALUE, &key));
    if (hr < 0)
        return hr;
    if (buffer)
        hr = query_value(key, value_name, type, expand, buffer, size);
    else if (alloc)
        hr = query_alloc(key, value_name, type, expand, alloc, bytes);
    else if (bytes)
        hr = IeFromWin32(RegQueryValueExW(key, value_name, nullptr, nullptr, nullptr, bytes));
    else
        hr = E_UNEXPECTED;
    RegCloseKey(key);
    return hr;
}

static HRESULT get_value(const GUID *id, int type, BOOL expand, void *buffer, DWORD size, BYTE **alloc, DWORD *bytes,
                         DWORD argc, const WCHAR *const *argv, BOOL ext)
{
    const IE_VALUE *v = find_value(id);
    if (!v)
        return NOT_FOUND;
    for (int hive = 0; hive < 4; hive++) {
        HRESULT hr = hive_value(v, hive, type, expand, buffer, size, alloc, bytes, argc, argv);
        if (hr != NOT_FOUND)
            return hr;
    }
    if (!ext)
        return default_value(v, expand, buffer, size, alloc, bytes);
    /* a value named by its arguments may have a schema entry of its own, whose default goes before the general one. */
    const IE_PATH *path = nullptr;
    for (USHORT p = 0; p < v->PathCount && !path; p++)
        if (g_ie_paths[v->FirstPath + p].Hives & 2)
            path = &g_ie_paths[v->FirstPath + p];
    for (USHORT p = 0; p < v->PathCount && !path; p++)
        if (g_ie_paths[v->FirstPath + p].Hives & 4)
            path = &g_ie_paths[v->FirstPath + p];
    if (!path)
        return NOT_FOUND;
    char name[1024];
    SIZE_T at = 0, used = 0;
    BOOL ascii = TRUE;
    for (const char *c = path->Format; *c; c++) {
        if (c[0] == '%' && c[1] == 's') {
            if (used >= argc || !argv[used])
                return E_INVALIDARG;
            for (const WCHAR *a = argv[used++]; *a; a++) {
                if (*a > 0x7F)
                    ascii = FALSE;
                if (at + 1 >= sizeof(name))
                    return SMALL_BUFFER;
                name[at++] = (char)*a;
            }
            c++;
            continue;
        }
        if (at + 1 >= sizeof(name))
            return SMALL_BUFFER;
        name[at++] = *c;
    }
    name[at] = 0;
    const IE_VALUE *target = nullptr;
    for (SIZE_T i = 0; ascii && i < sizeof(g_ie_value_paths) / sizeof(g_ie_value_paths[0]); i++)
        if (!_stricmp(g_ie_value_paths[i].Path, name))
            target = &g_ie_values[g_ie_value_paths[i].Value];
    if (target) {
        if (!equal_type(reg_type(entry_type(target)), type))
            return TYPE_MISMATCH;
        HRESULT hr = default_value(target, expand, buffer, size, alloc, bytes);
        if (hr != NOT_FOUND)
            return hr;
    }
    return default_value(v, expand, buffer, size, alloc, bytes);
}

static DWORD store_flags(const IE_VALUE *v)
{
    DWORD flags = entry_flags(v), result = 0;
    if (flags & 0x10)
        result |= 0x1000;
    if (flags & 0x1000)
        result |= 0x4000;
    return result;
}

static HRESULT write_path(const IE_VALUE *v, int hive, DWORD argc, const WCHAR *const *argv, HKEY *key,
                          WCHAR *value_name, BOOL create)
{
    if (hive < 0 || hive > 3)
        return NOT_FOUND;
    if (g_hive_filter[hive] && !(entry_flags(v) & g_hive_filter[hive]))
        return NOT_FOUND;
    const IE_PATH *path = nullptr;
    for (USHORT p = 0; p < v->PathCount && !path; p++)
        if (g_ie_paths[v->FirstPath + p].Hives & g_hive_bit[hive])
            path = &g_ie_paths[v->FirstPath + p];
    if (!path)
        return NOT_FOUND;
    WCHAR key_name[VALUE_CCH], subkey[VALUE_CCH];
    HRESULT hr = format_path(path->Format, key_name, value_name, argc, argv);
    if (hr < 0)
        return hr;
    HKEY root;
    hr = path_root(key_name, path->Hives, hive, &root, subkey);
    if (hr < 0)
        return hr;
    if (create)
        return IeFromWin32(RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, key, nullptr));
    return IeFromWin32(RegOpenKeyExW(root, subkey, 0, KEY_SET_VALUE, key));
}

static HRESULT set_value(const GUID *id, int hive, int type, const BYTE *data, DWORD size, DWORD argc,
                         const WCHAR *const *argv)
{
    const IE_VALUE *v = find_value(id);
    if (!v)
        return NOT_FOUND;
    HKEY key;
    WCHAR value_name[VALUE_CCH];
    HRESULT hr = write_path(v, hive, argc, argv, &key, value_name, TRUE);
    if (hr < 0)
        return hr;
    DWORD flags = store_flags(v);
    if (type == IE_TYPE_BOOL && (flags & 0x4000)) {
        const WCHAR *text = data && *(const DWORD *)data ? L"yes" : L"no";
        hr = IeFromWin32(RegSetValueExW(key, value_name, 0, REG_SZ, (const BYTE *)text,
                                        (DWORD)(wcslen(text) + 1) * sizeof(WCHAR)));
    } else
        hr = IeFromWin32(RegSetValueExW(key, value_name, 0, (DWORD)reg_type(type), data, size));
    if (hr >= 0 && (flags & 0x1000)) {
        WCHAR stamp[VALUE_CCH + 16];
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        if (wcslen(value_name) + 11 < VALUE_CCH) {
            wcscpy(stamp, value_name);
            wcscat(stamp, L"_TIMESTAMP");
            RegSetValueExW(key, stamp, 0, REG_BINARY, (const BYTE *)&now, sizeof(now));
        }
    }
    RegCloseKey(key);
    return hr;
}

HRESULT WINAPI IeGetValue(const GUID *id, DWORD type, DWORD expand, void *buffer, DWORD size, BYTE **alloc,
                          DWORD *bytes)
{
    return get_value(id, (int)type, expand != 0, buffer, size, alloc, bytes, 0, nullptr, FALSE);
}

HRESULT WINAPIV IeGetExtValue(const GUID *id, DWORD type, DWORD expand, void *buffer, DWORD size, BYTE **alloc,
                              DWORD *bytes, DWORD argc, ...)
{
    const WCHAR *argv[5] = {0};
    if (argc > 5)
        return E_INVALIDARG;
    va_list args;
    va_start(args, argc);
    for (DWORD i = 0; i < argc; i++)
        argv[i] = va_arg(args, const WCHAR *);
    va_end(args);
    return get_value(id, (int)type, expand != 0, buffer, size, alloc, bytes, argc, argv, TRUE);
}

HRESULT WINAPI IeSetValue(const GUID *id, DWORD hive, DWORD type, const BYTE *data, DWORD size)
{
    return set_value(id, (int)hive, (int)type, data, size, 0, nullptr);
}

HRESULT WINAPIV IeSetExtValue(const GUID *id, DWORD hive, DWORD type, const BYTE *data, DWORD size, DWORD argc, ...)
{
    const WCHAR *argv[5] = {0};
    if (argc > 5)
        return E_INVALIDARG;
    va_list args;
    va_start(args, argc);
    for (DWORD i = 0; i < argc; i++)
        argv[i] = va_arg(args, const WCHAR *);
    va_end(args);
    return set_value(id, (int)hive, (int)type, data, size, argc, argv);
}

HRESULT WINAPI IeDeleteValue(const GUID *id, DWORD hive)
{
    const IE_VALUE *v = find_value(id);
    if (!v)
        return NOT_FOUND;
    HKEY key;
    WCHAR value_name[VALUE_CCH];
    HRESULT hr = write_path(v, (int)hive, 0, nullptr, &key, value_name, FALSE);
    if (hr < 0)
        return hr;
    hr = IeFromWin32(RegDeleteValueW(key, value_name));
    RegCloseKey(key);
    return hr;
}

/* GetKeyPath: the registry key of a schema key in a hive, with the root its logical hive gives it. */
HRESULT WINAPI IeGetKeyPath(const GUID *id, DWORD hive, WCHAR *out, DWORD cch)
{
    const IE_VALUE *k = find_entry(g_ie_keys, sizeof(g_ie_keys) / sizeof(g_ie_keys[0]), id);
    if (!k)
        return NOT_FOUND;
    if (hive > 3 || (g_hive_filter[hive] && !(k->Word & g_hive_filter[hive])))
        return NOT_FOUND;
    const IE_PATH *path = nullptr;
    for (USHORT p = 0; p < k->PathCount && !path; p++)
        if (g_ie_paths[k->FirstPath + p].Hives & g_hive_bit[hive])
            path = &g_ie_paths[k->FirstPath + p];
    if (!path)
        return NOT_FOUND;
    WCHAR key_name[VALUE_CCH], value_name[VALUE_CCH];
    HRESULT hr = format_path(path->Format, key_name, value_name, 0, nullptr);
    if (hr < 0)
        return hr;
    const WCHAR *prefix = L"";
    if (path->Hives & 1) {
        static const WCHAR *const roots[4] = {L"HKLM\\Software\\Policies\\Microsoft\\", L"HKCU\\Software\\Policies\\Microsoft\\",
                                              L"HKCU\\Software\\Microsoft\\", L"HKLM\\Software\\Microsoft\\"};
        prefix = roots[hive];
    }
    if (!cch)
        return E_INVALIDARG;
    SIZE_T at = 0, room = cch - 1;
    for (const WCHAR *part[2] = {prefix, key_name}, **p = part; p < part + 2; p++)
        for (const WCHAR *c = *p; *c; c++) {
            if (at >= room) {
                out[at] = 0;
                return SMALL_BUFFER;
            }
            out[at++] = *c;
        }
  out[at] = 0;
  return S_OK;
}

static HRESULT get_value_in_hive(
  const GUID *id,
  DWORD hive,
  int type,
  BOOL expand,
  void *buffer,
  DWORD size,
  BYTE **alloc,
  DWORD *bytes,
  DWORD argc,
  const WCHAR *const *argv,
  BOOL ext
) {
  if (!id) {
    return E_INVALIDARG;
  }

  if (hive == 4) {
    return get_value(
      id, type, expand, buffer, size, alloc, bytes, argc, argv, ext
    );
  }

  if (hive > 3) {
    return NOT_FOUND;
  }

  const IE_VALUE *v = find_value(id);
  if (!v) {
    return NOT_FOUND;
  }

  HRESULT hr = hive_value(
    v, (int)hive, type, expand, buffer, size, alloc, bytes, argc, argv
  );
  if (hr == NOT_FOUND) {
    hr = in_hive_default(v, expand, (int)hive, buffer, size, alloc, bytes);
  }
  return hr;
}

HRESULT WINAPI IeGetValueInHive(
  const GUID *id,
  DWORD hive,
  DWORD type,
  DWORD expand,
  void *buffer,
  DWORD size,
  BYTE **alloc,
  DWORD *bytes
) {
  return get_value_in_hive(
    id, hive, (int)type, expand != 0, buffer, size, alloc, bytes,
    0, nullptr, FALSE
  );
}

HRESULT WINAPIV IeGetExtValueInHive(
  const GUID *id,
  DWORD hive,
  DWORD type,
  DWORD expand,
  void *buffer,
  DWORD size,
  BYTE **alloc,
  DWORD *bytes,
  DWORD argc,
  ...
) {
  const WCHAR *argv[5] = {0};
  if (argc > 5) {
    return E_INVALIDARG;
  }

  va_list args;
  va_start(args, argc);
  for (DWORD i = 0; i < argc; i++) {
    argv[i] = va_arg(args, const WCHAR *);
  }
  va_end(args);

  return get_value_in_hive(
    id, hive, (int)type, expand != 0, buffer, size, alloc, bytes,
    argc, argv, TRUE
  );
}

HRESULT WINAPIV IeDeleteExtValue(
  const GUID *id,
  DWORD hive,
  DWORD argc,
  ...
) {
  if (!id || argc > 5) {
    return E_INVALIDARG;
  }

  const WCHAR *argv[5] = {0};
  va_list args;
  va_start(args, argc);
  for (DWORD i = 0; i < argc; i++) {
    argv[i] = va_arg(args, const WCHAR *);
  }
  va_end(args);

  const IE_VALUE *v = find_value(id);
  if (!v) {
    return NOT_FOUND;
  }

  HKEY key;
  WCHAR value_name[VALUE_CCH];
  HRESULT hr = write_path(v, (int)hive, argc, argv, &key, value_name, FALSE);
  if (hr < 0) {
    return hr;
  }

  hr = IeFromWin32(RegDeleteValueW(key, value_name));
  RegCloseKey(key);
  return hr;
}

BOOL WINAPI IeIsPolicyValueSet(const GUID *id)
{
  if (!id) {
    return FALSE;
  }

  const IE_VALUE *v = find_value(id);
  if (!v) {
    return FALSE;
  }

  DWORD bytes = 0;
  HRESULT hr = hive_value(
    v, 1, entry_type(v), FALSE, nullptr, 0, nullptr, &bytes, 0, nullptr
  );
  if (hr >= 0) {
    return TRUE;
  }

  hr = hive_value(
    v, 0, entry_type(v), FALSE, nullptr, 0, nullptr, &bytes, 0, nullptr
  );
  return hr >= 0;
}

HRESULT WINAPI IeIsValueSetInHive(const GUID *id, DWORD hive, BOOL *exists)
{
  if (!exists) {
    return E_POINTER;
  }

  *exists = FALSE;
  if (!id || hive > 3) {
    return E_INVALIDARG;
  }

  const IE_VALUE *v = find_value(id);
  if (!v) {
    return NOT_FOUND;
  }

  DWORD bytes = 0;
  HRESULT hr = hive_value(
    v, (int)hive, entry_type(v), FALSE, nullptr, 0, nullptr, &bytes,
    0, nullptr
  );
  *exists = hr >= 0;
  return S_OK;
}

HRESULT WINAPI IeGetTimestamp(const GUID *id)
{
  if (!id) {
    return E_INVALIDARG;
  }

  FILETIME ft = {0};
  return get_value_in_hive(
    id, 2, 6, TRUE, &ft, sizeof(ft), nullptr, nullptr, 0, nullptr, FALSE
  );
}

HRESULT WINAPI IeSetTimestamp(const GUID *id)
{
  if (!id) {
    return E_INVALIDARG;
  }

  FILETIME now = {0};
  GetSystemTimeAsFileTime(&now);
  return set_value(id, 2, 6, (const BYTE *)&now, sizeof(now), 0, nullptr);
}
