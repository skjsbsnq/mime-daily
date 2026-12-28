/*
 * cfgmgr32: the kernel's device tree read through NtPlugPlayControl, and device properties from the registry Enum
 * keys. a DEVINST is per process: an index into the instance ids seen so far, the root first.
 */
#define MIME_BUILD_CFGMGR32
#include <mime/nt.h>
#include <mime/ntapi.h>
#include <mime/pnp.h>
#include <mime/win32/cfgmgr32.h>
#include "cfgmgr32_private.h"

#define MAX_NODES 1024

static WCHAR *g_nodes[MAX_NODES];
static DWORD g_count;
static RTL_CRITICAL_SECTION g_lock;

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
        RtlInitializeCriticalSection(&g_lock);
    return TRUE;
}

HANDLE start_device_worker(LPTHREAD_START_ROUTINE run, PVOID arg, DWORD *id)
{
  /* The loader knows the DLL by name. The worker's code can live in a
   * separate mapping and outlast the caller's reference. */
  HMODULE self;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, L"cfgmgr32.dll",
                          &self))
    return nullptr;
  return CreateThread(nullptr, 0, run, arg, 0, id);
}

/* assigns a handle the first time an id is seen. */
DEVINST node_of(PCWSTR id)
{
    RtlEnterCriticalSection(&g_lock);
    DEVINST found = 0;
    for (DWORD i = 0; i < g_count && !found; i++)
        if (!lstrcmpiW(g_nodes[i], id))
            found = i + 1;
    if (!found && g_count < MAX_NODES) {
        SIZE_T bytes = (lstrlenW(id) + 1) * sizeof(WCHAR);
        WCHAR *copy = HeapAlloc(GetProcessHeap(), 0, bytes);
        if (copy) {
            memcpy(copy, id, bytes);
            g_nodes[g_count++] = copy;
            found = g_count;
        }
    }
    RtlLeaveCriticalSection(&g_lock);
    return found;
}

PCWSTR id_of(DEVINST devinst)
{
    if (!g_count)
        node_of(ROOT_ID);
    RtlEnterCriticalSection(&g_lock);
    PCWSTR id = devinst && devinst <= g_count ? g_nodes[devinst - 1] : nullptr;
    RtlLeaveCriticalSection(&g_lock);
    return id;
}

BOOL is_root(PCWSTR id)
{
    return !lstrcmpiW(id, ROOT_ID);
}

/* the caller frees *out. */
NTSTATUS request(MIME_PNP_CLASS klass, ULONG flags, const GUID *guid, PCWSTR in, MIME_PNP_REQUEST **out)
{
    ULONG chars = 1024;
    for (;;) {
        if (chars > (UINT32_MAX - sizeof(MIME_PNP_REQUEST)) / sizeof(WCHAR))
            return STATUS_NO_MEMORY;
        ULONG size = (ULONG)sizeof(MIME_PNP_REQUEST) + chars * sizeof(WCHAR);
        MIME_PNP_REQUEST *r = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
        if (!r)
            return STATUS_NO_MEMORY;
        r->Flags = flags;
        if (guid)
            r->Class = *guid;
        if (in)
            lstrcpynW(r->Instance, in, RTL_NUMBER_OF(r->Instance));
        NTSTATUS status = NtPlugPlayControl(klass, r, size);
        if (status == STATUS_BUFFER_TOO_SMALL && r->OutChars > chars) {
            chars = r->OutChars;
            HeapFree(GetProcessHeap(), 0, r);
            continue;
        }
        if (!NT_SUCCESS(status)) {
            HeapFree(GetProcessHeap(), 0, r);
            return status;
        }
        if (klass == MIME_PNP_LIST_INTERFACES &&
            (!r->OutChars || r->OutChars > chars || r->Out[r->OutChars - 1] ||
             (r->OutChars > 1 && r->Out[r->OutChars - 2]))) {
            HeapFree(GetProcessHeap(), 0, r);
            return STATUS_INVALID_PARAMETER;
        }
        *out = r;
        return status;
    }
}

static NTSTATUS presence_status(PCWSTR id)
{
    if (is_root(id))
        return STATUS_SUCCESS;
    MIME_PNP_REQUEST *r;
    NTSTATUS status = request(MIME_PNP_STATUS, 0, nullptr, id, &r);
    if (NT_SUCCESS(status))
        HeapFree(GetProcessHeap(), 0, r);
    return status;
}

BOOL present(PCWSTR id)
{
    return NT_SUCCESS(presence_status(id));
}

static CONFIGRET open_enum_checked(PCWSTR id, REGSAM access, HKEY *key)
{
    WCHAR path[MAX_DEVICE_ID_LEN + 64] = L"SYSTEM\\CurrentControlSet\\Enum\\";
    lstrcatW(path, id);
    LSTATUS error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, access, key);
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
        return CR_NO_SUCH_DEVNODE;
    return error == ERROR_NOT_ENOUGH_MEMORY ? CR_OUT_OF_MEMORY : from_registry(error);
}

HKEY open_enum(PCWSTR id, REGSAM access)
{
    HKEY key;
    return open_enum_checked(id, access, &key) ? nullptr : key;
}

/* ------------------------------------------------------------------ device nodes */

CMAPI CONFIGRET WINAPI CM_Locate_DevNodeW(PDEVINST devinst, PCWSTR id, ULONG flags)
{
    if (!devinst)
        return CR_INVALID_POINTER;
    if (flags & ~CM_LOCATE_DEVNODE_BITS)
        return CR_INVALID_FLAG;
    *devinst = 0;
    if (!id || !id[0])
        id = ROOT_ID;
    if (lstrlenW(id) >= MAX_DEVICE_ID_LEN)
        return CR_INVALID_DEVICE_ID;
    if (!(flags & CM_LOCATE_DEVNODE_PHANTOM) && !present(id))
        return CR_NO_SUCH_DEVNODE;
    if ((flags & CM_LOCATE_DEVNODE_PHANTOM) && !is_root(id)) {
        HKEY key;
        CONFIGRET cr = open_enum_checked(id, KEY_READ, &key);
        if (cr)
            return cr;
        RegCloseKey(key);
    }
    *devinst = node_of(id);
    return *devinst ? CR_SUCCESS : CR_OUT_OF_MEMORY;
}

CMAPI CONFIGRET WINAPI CM_Locate_DevNodeA(PDEVINST devinst, PCSTR id, ULONG flags)
{
    WCHAR w[MAX_DEVICE_ID_LEN];
    if (id)
        MultiByteToWideChar(CP_ACP, 0, id, -1, w, MAX_DEVICE_ID_LEN);
    return CM_Locate_DevNodeW(devinst, id ? w : nullptr, flags);
}

static CONFIGRET related(PDEVINST out, DEVINST devinst, ULONG relation)
{
    if (!out)
        return CR_INVALID_POINTER;
    *out = 0;
    PCWSTR id = id_of(devinst);
    if (!id)
        return CR_INVALID_DEVNODE;
    MIME_PNP_REQUEST *r;
    if (is_root(id)) {
        if (relation != MIME_PNP_CHILD)
            return CR_NO_SUCH_DEVNODE;
        /* the root's first child is the first device without a parent. */
        if (!NT_SUCCESS(request(MIME_PNP_LIST_DEVICES, 0, nullptr, nullptr, &r)))
            return CR_NO_SUCH_DEVNODE;
        CONFIGRET cr = CR_NO_SUCH_DEVNODE;
        for (PCWSTR p = r->Out; *p && cr; p += lstrlenW(p) + 1) {
            MIME_PNP_REQUEST *parent;
            if (NT_SUCCESS(request(MIME_PNP_RELATED, MIME_PNP_PARENT, nullptr, p, &parent))) {
                HeapFree(GetProcessHeap(), 0, parent);
                continue;
            }
            *out = node_of(p);
            cr = CR_SUCCESS;
        }
        HeapFree(GetProcessHeap(), 0, r);
        return cr;
    }
    NTSTATUS status = request(MIME_PNP_RELATED, relation, nullptr, id, &r);
    if (!NT_SUCCESS(status)) {
        if (relation == MIME_PNP_PARENT && present(id)) {
            *out = node_of(ROOT_ID);
            return CR_SUCCESS;
        }
        return CR_NO_SUCH_DEVNODE;
    }
    *out = node_of(r->Out);
    HeapFree(GetProcessHeap(), 0, r);
    return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Get_Parent(PDEVINST out, DEVINST devinst, ULONG flags)
{
    return flags ? CR_INVALID_FLAG : related(out, devinst, MIME_PNP_PARENT);
}

CMAPI CONFIGRET WINAPI CM_Get_Child(PDEVINST out, DEVINST devinst, ULONG flags)
{
    return flags ? CR_INVALID_FLAG : related(out, devinst, MIME_PNP_CHILD);
}

CMAPI CONFIGRET WINAPI CM_Get_Sibling(PDEVINST out, DEVINST devinst, ULONG flags)
{
    return flags ? CR_INVALID_FLAG : related(out, devinst, MIME_PNP_SIBLING);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_ID_Size(PULONG length, DEVINST devinst, ULONG flags)
{
    if (!length)
        return CR_INVALID_POINTER;
    if (flags) {
        *length = 0;
        return CR_INVALID_FLAG;
    }
    PCWSTR id = id_of(devinst);
    if (!id)
        return CR_INVALID_DEVNODE;
    *length = (ULONG)lstrlenW(id);
    return CR_SUCCESS;
}

/* length includes the terminator; never claim success with an unterminated id. */
CMAPI CONFIGRET WINAPI CM_Get_Device_IDW(DEVINST devinst, PWSTR buffer, ULONG length, ULONG flags)
{
    if (!buffer)
        return CR_INVALID_POINTER;
    if (flags)
        return CR_INVALID_FLAG;
    PCWSTR id = id_of(devinst);
    if (!id)
        return CR_INVALID_DEVNODE;
    ULONG n = (ULONG)lstrlenW(id);
    memcpy(buffer, id, (n < length ? n : length) * sizeof(WCHAR));
    if (n < length)
        buffer[n] = 0;
    return n < length ? CR_SUCCESS : CR_BUFFER_SMALL;
}

CMAPI CONFIGRET WINAPI CM_Get_Device_IDA(DEVINST devinst, PSTR buffer, ULONG length, ULONG flags)
{
    if (!buffer)
        return CR_INVALID_POINTER;
    WCHAR w[MAX_DEVICE_ID_LEN + 1];
    CONFIGRET cr = CM_Get_Device_IDW(devinst, w, RTL_NUMBER_OF(w), flags);
    if (cr)
        return cr;
    int need = WideCharToMultiByte(CP_ACP, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (!need)
        return CR_FAILURE;
    if ((ULONG)need > length)
        return CR_BUFFER_SMALL;
    if (!WideCharToMultiByte(CP_ACP, 0, w, -1, buffer, need, nullptr, nullptr))
        return CR_FAILURE;
    return CR_SUCCESS;
}

/* A NULL HMACHINE selects the local tree. Remote configuration-manager
 * sessions are unsupported, and must not reinterpret remote DEVINSTs as local. */
CMAPI CONFIGRET WINAPI CM_Get_Device_ID_ExW(DEVINST devinst, PWSTR buffer, ULONG length, ULONG flags, HMACHINE machine)
{
    if (machine)
        return CR_CALL_NOT_IMPLEMENTED;
    return CM_Get_Device_IDW(devinst, buffer, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_ID_ExA(DEVINST devinst, PSTR buffer, ULONG length, ULONG flags, HMACHINE machine)
{
    if (machine)
        return CR_CALL_NOT_IMPLEMENTED;
    return CM_Get_Device_IDA(devinst, buffer, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_Status(PULONG status, PULONG problem, DEVINST devinst, ULONG flags)
{
    if (!status || !problem)
        return CR_INVALID_POINTER;
    PCWSTR id = id_of(devinst);
    if (!id)
        return CR_INVALID_DEVNODE;
    if (!present(id))
        return CR_NO_SUCH_DEVINST;
    /* every device belongs to a mime driver and cannot be disabled. */
    *status = DN_DRIVER_LOADED | DN_STARTED | DN_NT_ENUMERATOR | DN_NT_DRIVER;
    *problem = 0;
    return CR_SUCCESS;
}

/* ------------------------------------------------------------------ registry properties */

static PCWSTR value_name(ULONG property)
{
    switch (property) {
    case CM_DRP_DEVICEDESC:
        return L"DeviceDesc";
    case CM_DRP_HARDWAREID:
        return L"HardwareID";
    case CM_DRP_COMPATIBLEIDS:
        return L"CompatibleIDs";
    case CM_DRP_SERVICE:
        return L"Service";
    case CM_DRP_CLASS:
        return L"Class";
    case CM_DRP_CLASSGUID:
        return L"ClassGUID";
    case CM_DRP_DRIVER:
        return L"Driver";
    case CM_DRP_CONFIGFLAGS:
        return L"ConfigFlags";
    case CM_DRP_MFG:
        return L"Mfg";
    case CM_DRP_FRIENDLYNAME:
        return L"FriendlyName";
    case CM_DRP_LOCATION_INFORMATION:
        return L"LocationInformation";
    default:
        return nullptr;
    }
}

/* the enumerator is the first part of the instance id. */
static CONFIGRET enumerator(PCWSTR id, PULONG type, PVOID buffer, PULONG length)
{
    ULONG n = 0;
    while (id[n] && id[n] != L'\\')
        n++;
    ULONG need = (n + 1) * sizeof(WCHAR);
    if (type)
        *type = REG_SZ;
    if (!buffer || *length < need) {
        *length = need;
        return CR_BUFFER_SMALL;
    }
    memcpy(buffer, id, n * sizeof(WCHAR));
    ((PWCHAR)buffer)[n] = 0;
    *length = need;
    return CR_SUCCESS;
}

static LSTATUS device_text(HKEY key, PCWSTR name, DWORD *kind, PVOID buffer,
                           DWORD *size)
{
  WCHAR local[256], *text = local;
  DWORD bytes = sizeof(local);
  LSTATUS error = RegQueryValueExW(key, name, nullptr, kind, (BYTE *)text,
                                   &bytes);
  if (error == ERROR_MORE_DATA) {
    text = HeapAlloc(GetProcessHeap(), 0, bytes);
    if (!text)
      return ERROR_NOT_ENOUGH_MEMORY;
    error = RegQueryValueExW(key, name, nullptr, kind, (BYTE *)text, &bytes);
  }

  if (!error) {
    /* An INF reference stores the display text after the resource token. */
    PCWSTR value = text;
    DWORD count = bytes / sizeof(WCHAR);
    if (*kind == REG_SZ && count && text[0] == L'@') {
      for (DWORD i = 1; i + 1 < count && text[i]; i++) {
        if (text[i] == L'%' && text[i + 1] == L';') {
          value = text + i + 2;
          bytes -= (i + 2) * sizeof(WCHAR);
          break;
        }
      }
    }

    if (buffer && *size >= bytes)
      memcpy(buffer, value, bytes);
    else
      error = ERROR_MORE_DATA;
  }

  if (text != local)
    HeapFree(GetProcessHeap(), 0, text);
  *size = bytes;
  return error;
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_Registry_PropertyW(DEVINST devinst, ULONG property, PULONG type, PVOID buffer,
                                                         PULONG length, ULONG flags)
{
    if (!length)
        return CR_INVALID_POINTER;
    if (property < CM_DRP_DEVICEDESC || property > CM_DRP_MAX)
        return CR_INVALID_PROPERTY;
    PCWSTR id = id_of(devinst);
    if (!id)
        return CR_INVALID_DEVNODE;
    if (property == CM_DRP_ENUMERATOR_NAME)
        return enumerator(id, type, buffer, length);
    PCWSTR name = value_name(property);
    HKEY key = name ? open_enum(id, KEY_READ) : nullptr;
    if (!key)
        return CR_NO_SUCH_VALUE;
    DWORD kind = 0, size = buffer ? *length : 0;
    BOOL text = property == CM_DRP_DEVICEDESC || property == CM_DRP_MFG ||
                property == CM_DRP_FRIENDLYNAME;
    LSTATUS error = text ? device_text(key, name, &kind, buffer, &size)
                         : RegQueryValueExW(key, name, nullptr, &kind, buffer,
                                            &size);
    RegCloseKey(key);
    if (error == ERROR_FILE_NOT_FOUND)
        return CR_NO_SUCH_VALUE;
    if (type)
        *type = kind;
    *length = size;
    if (error == ERROR_MORE_DATA || (!buffer && !error))
        return CR_BUFFER_SMALL;
    return error ? CR_REGISTRY_ERROR : CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_Registry_PropertyA(DEVINST devinst, ULONG property, PULONG type, PVOID buffer,
                                                         PULONG length, ULONG flags)
{
    if (!length)
        return CR_INVALID_POINTER;
    BYTE wide[2048];
    ULONG size = sizeof(wide), kind = 0;
    CONFIGRET cr = CM_Get_DevNode_Registry_PropertyW(devinst, property, &kind, wide, &size, flags);
    if (cr)
        return cr;
    if (type)
        *type = kind;
    if (kind != REG_SZ && kind != REG_MULTI_SZ && kind != REG_EXPAND_SZ) {
        if (!buffer || *length < size) {
            *length = size;
            return CR_BUFFER_SMALL;
        }
        memcpy(buffer, wide, size);
        *length = size;
        return CR_SUCCESS;
    }
    int need = WideCharToMultiByte(CP_ACP, 0, (PCWSTR)wide, (int)(size / sizeof(WCHAR)), nullptr, 0, nullptr, nullptr);
    if (!buffer || *length < (ULONG)need) {
        *length = (ULONG)need;
        return CR_BUFFER_SMALL;
    }
    WideCharToMultiByte(CP_ACP, 0, (PCWSTR)wide, (int)(size / sizeof(WCHAR)), buffer, need, nullptr, nullptr);
    *length = (ULONG)need;
    return CR_SUCCESS;
}

/*
 * the key of a device that the flags name. the hardware key is Device Parameters of the instance and the software
 * key is the driver key of its class. the user's and a profile's keys repeat System\CurrentControlSet under the
 * user's hive and under the profile, where the hardware key is the instance itself. profile 0 is the current one.
 */
CONFIGRET devnode_key_path(PCWSTR id, ULONG profile, ULONG flags, HKEY *root, WCHAR *path)
{
    if ((flags & CM_REGISTRY_CONFIG) && profile > 9999)
        return CR_INVALID_DATA;

    WCHAR driver[44] = {}; /* {class-guid}\0000, including the terminator. */
    if (flags & CM_REGISTRY_SOFTWARE) {
        WCHAR instance[MAX_DEVICE_ID_LEN + 40] = L"SYSTEM\\CurrentControlSet\\Enum\\";
        lstrcatW(instance, id);
        DWORD bytes = sizeof(driver);
        LSTATUS error = RegGetValueW(HKEY_LOCAL_MACHINE, instance, L"Driver", RRF_RT_REG_SZ, nullptr, driver, &bytes);
        if (error == ERROR_ACCESS_DENIED)
            return CR_ACCESS_DENIED;
        /* A malformed Driver value must not select a whole class subtree for deletion. */
        GUID klass;
        if (error || lstrlenW(driver) != 43 || driver[38] != L'\\' || !parse_guid(driver, &klass))
            return CR_NO_SUCH_REGISTRY_KEY;
        for (int i = 39; i < 43; i++)
            if (driver[i] < L'0' || driver[i] > L'9')
                return CR_NO_SUCH_REGISTRY_KEY;
    }
    *root = flags & CM_REGISTRY_USER ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
    if (flags & CM_REGISTRY_CONFIG) {
        if (!profile) {
            DWORD current, bytes = sizeof(current);
            LSTATUS error = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\IDConfigDB",
                                         L"CurrentConfig", RRF_RT_REG_DWORD, nullptr, &current, &bytes);
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
                profile = 1; /* Default when no profile is configured. */
            else if (error)
                return error == ERROR_ACCESS_DENIED ? CR_ACCESS_DENIED : CR_REGISTRY_ERROR;
            else if (bytes != sizeof(current) || !current || current > 9999)
                return CR_INVALID_DATA;
            else
                profile = current;
        }
        _snwprintf(path, DEVNODE_KEY_PATH_CHARS,
                   L"SYSTEM\\CurrentControlSet\\Hardware Profiles\\%04lu\\System\\CurrentControlSet\\", profile);
    } else {
        lstrcpyW(path, flags & CM_REGISTRY_USER ? L"System\\CurrentControlSet\\" : L"SYSTEM\\CurrentControlSet\\");
    }
    if (flags & CM_REGISTRY_SOFTWARE) {
        lstrcatW(path, L"Control\\Class\\");
        lstrcatW(path, driver);
        return CR_SUCCESS;
    }
    lstrcatW(path, L"Enum\\");
    lstrcatW(path, id);
    if (!(flags & (CM_REGISTRY_USER | CM_REGISTRY_CONFIG)))
        lstrcatW(path, L"\\Device Parameters");
    return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Open_DevNode_Key(DEVINST devinst, REGSAM access, ULONG profile, DWORD disposition,
                                           HKEY *out, ULONG flags)
{
    if (!out)
        return CR_INVALID_POINTER;
    *out = nullptr;
    if (!devinst)
        return CR_INVALID_DEVNODE;
    if ((flags & ~(ULONG)(CM_REGISTRY_SOFTWARE | CM_REGISTRY_USER | CM_REGISTRY_CONFIG)) ||
        (flags & (CM_REGISTRY_USER | CM_REGISTRY_CONFIG)) == (CM_REGISTRY_USER | CM_REGISTRY_CONFIG))
        return CR_INVALID_FLAG;
    /* RegDisposition_OpenAlways is 0 and makes the key if it is not there, RegDisposition_OpenExisting is 1. */
    if (disposition > RegDisposition_OpenExisting || ((flags & CM_REGISTRY_CONFIG) && profile > 9999))
        return CR_INVALID_DATA;
    PCWSTR id = id_of(devinst);
    if (!id)
        return CR_INVALID_DEVNODE;
    WCHAR path[MAX_DEVICE_ID_LEN + 256];
    HKEY root;
    CONFIGRET cr = devnode_key_path(id, profile, flags, &root, path);
    if (cr)
        return cr;
    LSTATUS error = disposition == RegDisposition_OpenAlways
                        ? RegCreateKeyExW(root, path, 0, nullptr, 0, access, nullptr, out, nullptr)
                        : RegOpenKeyExW(root, path, 0, access, out);
    if (error)
        *out = nullptr;
    if (error == ERROR_ACCESS_DENIED)
        return CR_ACCESS_DENIED;
    return error ? CR_NO_SUCH_REGISTRY_KEY : CR_SUCCESS;
}

/* ------------------------------------------------------------------ DEVPKEY properties */

BOOL key_is(const DEVPROPKEY *a, const DEVPROPKEY *b)
{
    return a->pid == b->pid && !memcmp(&a->fmtid, &b->fmtid, sizeof(GUID));
}

CONFIGRET put(DEVPROPTYPE kind, const void *data, ULONG size, DEVPROPTYPE *type, PBYTE buffer, PULONG length)
{
    *type = kind;
    if (!buffer || *length < size) {
        *length = size;
        return CR_BUFFER_SMALL;
    }
    memcpy(buffer, data, size);
    *length = size;
    return CR_SUCCESS;
}

static int hex(WCHAR c)
{
    if (c >= L'0' && c <= L'9')
        return c - L'0';
    if (c >= L'a' && c <= L'f')
        return c - L'a' + 10;
    if (c >= L'A' && c <= L'F')
        return c - L'A' + 10;
    return -1;
}

/* {xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx} */
BOOL parse_guid(PCWSTR text, GUID *out)
{
    static const BYTE DIGITS[] = {8, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2};
    ULONG v[11];
    if (*text++ != L'{')
        return FALSE;
    for (int i = 0; i < 11; i++) {
        v[i] = 0;
        for (int d = 0; d < DIGITS[i]; d++) {
            int h = hex(*text++);
            if (h < 0)
                return FALSE;
            v[i] = v[i] << 4 | (ULONG)h;
        }
        if ((i < 3 || i == 4) && *text++ != L'-')
            return FALSE;
    }
    if (*text != L'}')
        return FALSE;
    *out = (GUID){v[0], (USHORT)v[1], (USHORT)v[2],
                  {(BYTE)v[3], (BYTE)v[4], (BYTE)v[5], (BYTE)v[6], (BYTE)v[7], (BYTE)v[8], (BYTE)v[9], (BYTE)v[10]}};
    return TRUE;
}

/* the classes are the keys of the registry that are named by a guid: setup classes, or interface classes with flag 1. */
CMAPI CONFIGRET WINAPI CM_Enumerate_Classes(ULONG index, GUID *guid, ULONG flags)
{
    if (!guid)
        return CR_INVALID_POINTER;
    if (flags > 1)
        return CR_INVALID_FLAG;
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      flags ? L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses"
                            : L"SYSTEM\\CurrentControlSet\\Control\\Class",
                      0, KEY_ENUMERATE_SUB_KEYS, &key))
        return CR_REGISTRY_ERROR;
    WCHAR name[64];
    DWORD length = RTL_NUMBER_OF(name);
    LONG error = RegEnumKeyExW(key, index, name, &length, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(key);
    if (error == ERROR_NO_MORE_ITEMS)
        return CR_NO_SUCH_VALUE;
    if (error == ERROR_MORE_DATA)
        return CR_INVALID_DATA;
    if (error)
        return CR_REGISTRY_ERROR;
    GUID parsed;
    if (!parse_guid(name, &parsed))
        return CR_INVALID_DATA;
    *guid = parsed;
    return CR_SUCCESS;
}


static const DEVPROPKEY g_pk_driver = {
    {0xA45C254Eu, 0xDF1Cu, 0x4EFDu, {0x80u, 0x20u, 0x67u, 0xD1u, 0x46u, 0xA8u, 0x50u, 0xE0u}}, 11u};
static const DEVPROPKEY g_pk_bus_number = {
    {0xA45C254Eu, 0xDF1Cu, 0x4EFDu, {0x80u, 0x20u, 0x67u, 0xD1u, 0x46u, 0xA8u, 0x50u, 0xE0u}}, 23u};
static const DEVPROPKEY g_pk_enumerator = {
    {0xA45C254Eu, 0xDF1Cu, 0x4EFDu, {0x80u, 0x20u, 0x67u, 0xD1u, 0x46u, 0xA8u, 0x50u, 0xE0u}}, 24u};
static const DEVPROPKEY g_pk_address = {
    {0xA45C254Eu, 0xDF1Cu, 0x4EFDu, {0x80u, 0x20u, 0x67u, 0xD1u, 0x46u, 0xA8u, 0x50u, 0xE0u}}, 30u};
static const DEVPROPKEY g_pk_driver_date = {
    {0xA8B865DDu, 0x2E3Du, 0x4094u, {0xADu, 0x97u, 0xE5u, 0x93u, 0xA7u, 0x0Cu, 0x75u, 0xD6u}}, 2u};
static const DEVPROPKEY g_pk_driver_version = {
    {0xA8B865DDu, 0x2E3Du, 0x4094u, {0xADu, 0x97u, 0xE5u, 0x93u, 0xA7u, 0x0Cu, 0x75u, 0xD6u}}, 3u};
static const DEVPROPKEY g_pk_driver_desc = {
    {0xA8B865DDu, 0x2E3Du, 0x4094u, {0xADu, 0x97u, 0xE5u, 0x93u, 0xA7u, 0x0Cu, 0x75u, 0xD6u}}, 4u};
static const DEVPROPKEY g_pk_driver_inf_path = {
    {0xA8B865DDu, 0x2E3Du, 0x4094u, {0xADu, 0x97u, 0xE5u, 0x93u, 0xA7u, 0x0Cu, 0x75u, 0xD6u}}, 5u};
static const DEVPROPKEY g_pk_driver_inf_section = {
    {0xA8B865DDu, 0x2E3Du, 0x4094u, {0xADu, 0x97u, 0xE5u, 0x93u, 0xA7u, 0x0Cu, 0x75u, 0xD6u}}, 6u};
static const DEVPROPKEY g_pk_driver_provider = {
    {0xA8B865DDu, 0x2E3Du, 0x4094u, {0xADu, 0x97u, 0xE5u, 0x93u, 0xA7u, 0x0Cu, 0x75u, 0xD6u}}, 9u};
static const DEVPROPKEY g_pk_phys_location = {
    {0x540B947Eu, 0x8B40u, 0x45BCu, {0xA8u, 0xA2u, 0x6Au, 0x0Bu, 0x89u, 0x4Cu, 0xBDu, 0xA2u}}, 9u};
static const DEVPROPKEY g_pk_bios_name = {
    {0x540B947Eu, 0x8B40u, 0x45BCu, {0xA8u, 0xA2u, 0x6Au, 0x0Bu, 0x89u, 0x4Cu, 0xBDu, 0xA2u}}, 10u};
static const DEVPROPKEY g_pk_devnode_status = {
    {0x4340A6C5u, 0x93FAu, 0x4706u, {0x97u, 0x2Cu, 0x7Bu, 0x64u, 0x80u, 0x08u, 0xA5u, 0xA7u}}, 2u};
static const DEVPROPKEY g_pk_problem_code = {
    {0x4340A6C5u, 0x93FAu, 0x4706u, {0x97u, 0x2Cu, 0x7Bu, 0x64u, 0x80u, 0x08u, 0xA5u, 0xA7u}}, 3u};
static const GUID g_fmtid_hid_if = {
    0xCBF38310u, 0x4A17u, 0x4310u, {0xA1u, 0xEBu, 0x24u, 0x7Fu, 0x0Bu, 0x67u, 0x59u, 0x3Bu}};

static HKEY open_driver_class(PCWSTR id)
{
    HKEY ek = open_enum(id, KEY_READ);
    if (!ek)
        return nullptr;
    WCHAR drv[128] = {};
    DWORD bytes = sizeof(drv) - sizeof(WCHAR);
    DWORD reg_type = 0;
    LSTATUS st = RegQueryValueExW(ek, L"Driver", nullptr, &reg_type, (BYTE *)drv, &bytes);
    RegCloseKey(ek);
    if (st != ERROR_SUCCESS || reg_type != REG_SZ || !drv[0])
        return nullptr;
    WCHAR path[224] = L"SYSTEM\\CurrentControlSet\\Control\\Class\\";
    if ((SIZE_T)lstrlenW(path) + (SIZE_T)lstrlenW(drv) >= RTL_NUMBER_OF(path))
        return nullptr;
    lstrcatW(path, drv);
    HKEY ck = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &ck) != 0)
        return nullptr;
    return ck;
}

static BOOL parse_uint_after(PCWSTR text, PCWSTR prefix, ULONG *out)
{
    int plen = lstrlenW(prefix);
    for (PCWSTR p = text; *p; p++) {
        if (_wcsnicmp(p, prefix, plen) == 0) {
            p += plen;
            if (*p < L'0' || *p > L'9')
                return FALSE;
            ULONG v = 0;
            while (*p >= L'0' && *p <= L'9') {
                v = v * 10u + (ULONG)(*p - L'0');
                p++;
            }
            *out = v;
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL parse_hex16_after(PCWSTR text, PCWSTR prefix, USHORT *out)
{
    int plen = lstrlenW(prefix);
    for (PCWSTR p = text; *p; p++) {
        if (_wcsnicmp(p, prefix, plen) == 0) {
            p += plen;
            ULONG v = 0;
            UINT digits = 0;
            while (digits < 4) {
                WCHAR ch = p[digits];
                ULONG d = 0;
                if (ch >= L'0' && ch <= L'9')
                    d = (ULONG)(ch - L'0');
                else if (ch >= L'a' && ch <= L'f')
                    d = (ULONG)(ch - L'a' + 10);
                else if (ch >= L'A' && ch <= L'F')
                    d = (ULONG)(ch - L'A' + 10);
                else
                    break;
                v = (v << 4) | d;
                digits++;
            }
            if (digits) {
                *out = (USHORT)v;
                return TRUE;
            }
        }
    }
    return FALSE;
}

static BOOL parse_driver_date_ft(PCWSTR text, FILETIME *ft)
{
    ULONG vals[3] = {};
    PCWSTR p = text;
    for (UINT i = 0; i < 3; i++) {
        if (*p < L'0' || *p > L'9')
            return FALSE;
        ULONG v = 0;
        while (*p >= L'0' && *p <= L'9') {
            v = v * 10u + (ULONG)(*p - L'0');
            p++;
        }
        vals[i] = v;
        if (i < 2) {
            if (*p != L'-' && *p != L'/')
                return FALSE;
            p++;
        }
    }
    SYSTEMTIME st = {};
    st.wMonth = (WORD)vals[0];
    st.wDay = (WORD)vals[1];
    st.wYear = (WORD)vals[2];
    return SystemTimeToFileTime(&st, ft);
}

static CONFIGRET query_class_str(PCWSTR id, PCWSTR val_name, DEVPROPTYPE *type, PBYTE buffer, PULONG size)
{
    HKEY ck = open_driver_class(id);
    if (!ck)
        return CR_NO_SUCH_VALUE;
    WCHAR text[256] = {};
    DWORD bytes = sizeof(text) - sizeof(WCHAR);
    DWORD reg_type = 0;
    LSTATUS st = RegQueryValueExW(ck, val_name, nullptr, &reg_type, (BYTE *)text, &bytes);
    RegCloseKey(ck);
    if (st != ERROR_SUCCESS || reg_type != REG_SZ)
        return CR_NO_SUCH_VALUE;
    return put(DEVPROP_TYPE_STRING, text, (lstrlenW(text) + 1) * sizeof(WCHAR), type, buffer, size);
}

static CONFIGRET query_hid_interface_prop(PCWSTR path, PCWSTR device, const GUID *iface_class, const DEVPROPKEY *key,
                                          DEVPROPTYPE *type, PBYTE buffer, PULONG size)
{
    if (memcmp(&key->fmtid, &g_fmtid_hid_if, sizeof(GUID)) != 0)
        return CR_NO_SUCH_VALUE;
    if (_wcsnicmp(device, L"HID\\", 4) != 0 && _wcsnicmp(device, L"USB\\", 4) != 0)
        return CR_NO_SUCH_VALUE;
    USHORT vid = 0, pid = 0, rev = 0x0100u;
    USHORT usage_page = 0, usage_id = 0;
    BOOL have_vid = parse_hex16_after(device, L"VID_", &vid);
    BOOL have_pid = parse_hex16_after(device, L"PID_", &pid);
    parse_hex16_after(device, L"REV_", &rev);

    HKEY ek = open_enum(device, KEY_READ);
    if (ek) {
        WCHAR hwids[512] = {};
        DWORD bytes = sizeof(hwids) - 2 * sizeof(WCHAR);
        DWORD reg_type = 0;
        if (RegQueryValueExW(ek, L"HardwareID", nullptr, &reg_type, (BYTE *)hwids, &bytes) == 0) {
            for (PCWSTR q = hwids; *q; q += lstrlenW(q) + 1) {
                if (!have_vid)
                    have_vid = parse_hex16_after(q, L"VID_", &vid);
                if (!have_pid)
                    have_pid = parse_hex16_after(q, L"PID_", &pid);
                if (!usage_page)
                    parse_hex16_after(q, L"UP:", &usage_page);
                if (!usage_id)
                    parse_hex16_after(q, L"_U:", &usage_id);
            }
        }
        RegCloseKey(ek);
    }
    if (!usage_page || !usage_id) {
        static const GUID kbd_guid = {
            0x884B96C3u, 0x56EFu, 0x11D1u, {0xBCu, 0x8Cu, 0x00u, 0xA0u, 0xC9u, 0x14u, 0x05u, 0xDDu}};
        static const GUID mou_guid = {
            0x378DE44Cu, 0x56EFu, 0x11D1u, {0xBCu, 0x8Cu, 0x00u, 0xA0u, 0xC9u, 0x14u, 0x05u, 0xDDu}};
        if (iface_class && memcmp(iface_class, &kbd_guid, sizeof(GUID)) == 0) {
            usage_page = 0x0001u;
            usage_id = 0x0006u;
        } else if (iface_class && memcmp(iface_class, &mou_guid, sizeof(GUID)) == 0) {
            usage_page = 0x0001u;
            usage_id = 0x0002u;
        }
    }
    (void)path;
    switch (key->pid) {
    case 2u:
        if (!usage_page)
            return CR_NO_SUCH_VALUE;
        return put(DEVPROP_TYPE_UINT16, &usage_page, sizeof(usage_page), type, buffer, size);
    case 3u:
        if (!usage_id)
            return CR_NO_SUCH_VALUE;
        return put(DEVPROP_TYPE_UINT16, &usage_id, sizeof(usage_id), type, buffer, size);
    case 4u: {
        BYTE ro = 0;
        return put(DEVPROP_TYPE_BOOLEAN, &ro, sizeof(ro), type, buffer, size);
    }
    case 5u:
        if (!have_vid)
            return CR_NO_SUCH_VALUE;
        return put(DEVPROP_TYPE_UINT16, &vid, sizeof(vid), type, buffer, size);
    case 6u:
        if (!have_pid)
            return CR_NO_SUCH_VALUE;
        return put(DEVPROP_TYPE_UINT16, &pid, sizeof(pid), type, buffer, size);
    case 7u:
        return put(DEVPROP_TYPE_UINT16, &rev, sizeof(rev), type, buffer, size);
    case 8u: {
        ULONG bg = 0;
        return put(DEVPROP_TYPE_UINT32, &bg, sizeof(bg), type, buffer, size);
    }
    default:
        return CR_NO_SUCH_VALUE;
    }
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_PropertyW(DEVINST devinst, const DEVPROPKEY *key, DEVPROPTYPE *type,
                                                PBYTE buffer, PULONG size, ULONG flags)
{
    if (!key || !type || !size)
        return CR_INVALID_POINTER;
    if (flags)
        return CR_INVALID_FLAG;
    PCWSTR id = id_of(devinst);
    if (!id)
        return CR_INVALID_DEVNODE;
    if (key_is(key, &DEVPKEY_Device_InstanceId))
        return put(DEVPROP_TYPE_STRING, id, (lstrlenW(id) + 1) * sizeof(WCHAR), type, buffer, size);
    if (key_is(key, &DEVPKEY_Device_Parent)) {
        DEVINST parent;
        WCHAR pid[MAX_DEVICE_ID_LEN + 1];
        if (CM_Get_Parent(&parent, devinst, 0) || CM_Get_Device_IDW(parent, pid, RTL_NUMBER_OF(pid), 0))
            return CR_NO_SUCH_VALUE;
        return put(DEVPROP_TYPE_STRING, pid, (lstrlenW(pid) + 1) * sizeof(WCHAR), type, buffer, size);
    }
    static const struct {
        const DEVPROPKEY *key;
        ULONG property;
    } REGISTRY[] = {
        {&DEVPKEY_Device_DeviceDesc, CM_DRP_DEVICEDESC},     {&DEVPKEY_Device_HardwareIds, CM_DRP_HARDWAREID},
        {&DEVPKEY_Device_CompatibleIds, CM_DRP_COMPATIBLEIDS}, {&DEVPKEY_Device_Service, CM_DRP_SERVICE},
        {&DEVPKEY_Device_Class, CM_DRP_CLASS},               {&DEVPKEY_Device_ClassGuid, CM_DRP_CLASSGUID},
        {&g_pk_driver, CM_DRP_DRIVER},
        {&DEVPKEY_Device_Manufacturer, CM_DRP_MFG},          {&DEVPKEY_Device_FriendlyName, CM_DRP_FRIENDLYNAME},
        {&DEVPKEY_Device_LocationInfo, CM_DRP_LOCATION_INFORMATION},
        {&g_pk_enumerator, CM_DRP_ENUMERATOR_NAME},
        {&DEVPKEY_Device_BusReportedDeviceDesc, CM_DRP_DEVICEDESC},
        {&DEVPKEY_NAME, CM_DRP_FRIENDLYNAME},
    };
    for (DWORD i = 0; i < RTL_NUMBER_OF(REGISTRY); i++) {
        if (!key_is(key, REGISTRY[i].key))
            continue;
        BYTE data[2048];
        ULONG length = sizeof(data), kind;
        CONFIGRET cr = CM_Get_DevNode_Registry_PropertyW(devinst, REGISTRY[i].property, &kind, data, &length, 0);
        /* like windows' DEVPKEY_NAME, the name falls back to the description. */
        if (cr == CR_NO_SUCH_VALUE && key_is(key, &DEVPKEY_NAME)) {
            length = sizeof(data);
            cr = CM_Get_DevNode_Registry_PropertyW(devinst, CM_DRP_DEVICEDESC, &kind, data, &length, 0);
        }
        if (cr)
            return cr;
        if (REGISTRY[i].property == CM_DRP_CLASSGUID) {
            GUID guid;
            return parse_guid((PCWSTR)data, &guid) ? put(DEVPROP_TYPE_GUID, &guid, sizeof(guid), type, buffer, size)
                                                    : CR_INVALID_DATA;
        }
        return put(kind == REG_MULTI_SZ ? DEVPROP_TYPE_STRING_LIST : DEVPROP_TYPE_STRING, data, length, type, buffer,
                   size);
    }
    if (key_is(key, &DEVPKEY_Device_ContainerId)) {
        HKEY k;
        CONFIGRET cr = open_enum_checked(id, KEY_READ, &k);
        if (cr)
            return cr == CR_NO_SUCH_DEVNODE ? CR_NO_SUCH_VALUE : cr;
        WCHAR text[64] = {};
        DWORD bytes = sizeof(text);
        LSTATUS error = RegQueryValueExW(k, L"ContainerID", nullptr, nullptr, (BYTE *)text, &bytes);
        RegCloseKey(k);
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND || error == ERROR_MORE_DATA)
            return CR_NO_SUCH_VALUE;
        if (error)
            return error == ERROR_NOT_ENOUGH_MEMORY ? CR_OUT_OF_MEMORY : from_registry(error);
        GUID guid;
        if (bytes % sizeof(WCHAR) || !parse_guid(text, &guid))
            return CR_NO_SUCH_VALUE;
        return put(DEVPROP_TYPE_GUID, &guid, sizeof(guid), type, buffer, size);
    }
    if (key_is(key, &g_pk_devnode_status) || key_is(key, &g_pk_problem_code)) {
        ULONG st = 0, prob = 0;
        CONFIGRET cr = CM_Get_DevNode_Status(&st, &prob, devinst, 0);
        if (cr)
            return cr;
        ULONG val = key_is(key, &g_pk_devnode_status) ? st : prob;
        return put(DEVPROP_TYPE_UINT32, &val, sizeof(val), type, buffer, size);
    }
    if (key_is(key, &g_pk_driver_date)) {
        HKEY ck = open_driver_class(id);
        if (!ck)
            return CR_NO_SUCH_VALUE;
        FILETIME ft = {};
        DWORD bytes = sizeof(ft), reg_type = 0;
        BOOL ok = RegQueryValueExW(ck, L"DriverDateData", nullptr, &reg_type, (BYTE *)&ft, &bytes) == 0 &&
                  bytes == sizeof(ft);
        if (!ok) {
            WCHAR ds[64] = {};
            bytes = sizeof(ds) - sizeof(WCHAR);
            if (RegQueryValueExW(ck, L"DriverDate", nullptr, &reg_type, (BYTE *)ds, &bytes) == 0 &&
                reg_type == REG_SZ)
                ok = parse_driver_date_ft(ds, &ft);
        }
        RegCloseKey(ck);
        return ok ? put(DEVPROP_TYPE_FILETIME, &ft, sizeof(ft), type, buffer, size) : CR_NO_SUCH_VALUE;
    }
    if (key_is(key, &g_pk_driver_version))
        return query_class_str(id, L"DriverVersion", type, buffer, size);
    if (key_is(key, &g_pk_driver_desc)) {
        CONFIGRET cr = query_class_str(id, L"DriverDesc", type, buffer, size);
        if (cr != CR_NO_SUCH_VALUE)
            return cr;
        WCHAR desc[256] = {};
        ULONG len = sizeof(desc), kind = 0;
        cr = CM_Get_DevNode_Registry_PropertyW(devinst, CM_DRP_DEVICEDESC, &kind, (BYTE *)desc, &len, 0);
        return cr ? cr : put(DEVPROP_TYPE_STRING, desc, len, type, buffer, size);
    }
    if (key_is(key, &g_pk_driver_inf_path))
        return query_class_str(id, L"InfPath", type, buffer, size);
    if (key_is(key, &g_pk_driver_inf_section))
        return query_class_str(id, L"InfSection", type, buffer, size);
    if (key_is(key, &g_pk_driver_provider)) {
        CONFIGRET cr = query_class_str(id, L"ProviderName", type, buffer, size);
        if (cr != CR_NO_SUCH_VALUE)
            return cr;
        WCHAR mfg[256] = {};
        ULONG len = sizeof(mfg), kind = 0;
        cr = CM_Get_DevNode_Registry_PropertyW(devinst, CM_DRP_MFG, &kind, (BYTE *)mfg, &len, 0);
        return cr ? cr : put(DEVPROP_TYPE_STRING, mfg, len, type, buffer, size);
    }
    if (key_is(key, &g_pk_bus_number) || key_is(key, &g_pk_address)) {
        BOOL want_bus = key_is(key, &g_pk_bus_number);
        HKEY ek = open_enum(id, KEY_READ);
        if (ek) {
            ULONG val = 0;
            DWORD bytes = sizeof(val), reg_type = 0;
            if (RegQueryValueExW(ek, want_bus ? L"BusNumber" : L"Address", nullptr, &reg_type, (BYTE *)&val,
                                 &bytes) == 0 && reg_type == REG_DWORD) {
                RegCloseKey(ek);
                return put(DEVPROP_TYPE_UINT32, &val, sizeof(val), type, buffer, size);
            }
            WCHAR loc[256] = {};
            bytes = sizeof(loc) - sizeof(WCHAR);
            BOOL have_loc = RegQueryValueExW(ek, L"LocationInformation", nullptr, &reg_type, (BYTE *)loc, &bytes) ==
                                0 && reg_type == REG_SZ;
            RegCloseKey(ek);
            if (have_loc) {
                ULONG bus = 0, dev = 0, fn = 0;
                if (want_bus && parse_uint_after(loc, L"PCI bus ", &bus))
                    return put(DEVPROP_TYPE_UINT32, &bus, sizeof(bus), type, buffer, size);
                if (!want_bus && parse_uint_after(loc, L"device ", &dev) &&
                    parse_uint_after(loc, L"function ", &fn)) {
                    ULONG addr = (dev << 16) | (fn & 0xFFFFu);
                    return put(DEVPROP_TYPE_UINT32, &addr, sizeof(addr), type, buffer, size);
                }
            }
        }
        return CR_NO_SUCH_VALUE;
    }
    if (key_is(key, &g_pk_bios_name)) {
        HKEY ek = open_enum(id, KEY_READ);
        if (ek) {
            WCHAR name[256] = {};
            DWORD bytes = sizeof(name) - sizeof(WCHAR), reg_type = 0;
            if (RegQueryValueExW(ek, L"BiosDeviceName", nullptr, &reg_type, (BYTE *)name, &bytes) == 0 &&
                reg_type == REG_SZ) {
                RegCloseKey(ek);
                return put(DEVPROP_TYPE_STRING, name, (lstrlenW(name) + 1) * sizeof(WCHAR), type, buffer, size);
            }
            RegCloseKey(ek);
        }
        if (_wcsnicmp(id, L"ACPI\\", 5) == 0) {
            WCHAR hid[64] = {};
            PCWSTR p = id + 5;
            UINT n = 0;
            while (p[n] && p[n] != L'\\' && n + 1 < RTL_NUMBER_OF(hid)) {
                hid[n] = p[n];
                n++;
            }
            hid[n] = 0;
            WCHAR bios[96] = {};
            if (!_wcsicmp(hid, L"PNP0A08") || !_wcsicmp(hid, L"PNP0A03"))
                lstrcpyW(bios, L"\\_SB.PCI0");
            else if (hid[0]) {
                lstrcpyW(bios, L"\\_SB.");
                lstrcatW(bios, hid);
            }
            if (bios[0])
                return put(DEVPROP_TYPE_STRING, bios, (lstrlenW(bios) + 1) * sizeof(WCHAR), type, buffer, size);
        }
        return CR_NO_SUCH_VALUE;
    }
    if (key_is(key, &g_pk_phys_location)) {
        HKEY ek = open_enum(id, KEY_READ);
        if (ek) {
            BYTE pld[64] = {};
            DWORD bytes = sizeof(pld), reg_type = 0;
            if (RegQueryValueExW(ek, L"PhysicalDeviceLocation", nullptr, &reg_type, pld, &bytes) == 0 &&
                reg_type == REG_BINARY && bytes) {
                RegCloseKey(ek);
                return put(DEVPROP_TYPE_BINARY, pld, bytes, type, buffer, size);
            }
            RegCloseKey(ek);
        }
        return CR_NO_SUCH_VALUE;
    }
    return CR_NO_SUCH_VALUE;
}

/* ------------------------------------------------------------------ interfaces */

/* Use the live result as the snapshot for both sizing and copying. OutChars includes the final nul. */
static CONFIGRET interface_list(GUID *klass, PCWSTR device, ULONG flags, MIME_PNP_REQUEST **out)
{
    if (flags & ~CM_GET_DEVICE_INTERFACE_LIST_ALL_DEVICES)
        return CR_INVALID_FLAG;
    if (!klass)
        return CR_INVALID_POINTER;
    BOOL all = (flags & CM_GET_DEVICE_INTERFACE_LIST_ALL_DEVICES) != 0;
    if (device && device[0]) {
        if (lstrlenW(device) >= MAX_DEVICE_ID_LEN)
            return CR_INVALID_DEVICE_ID;
        NTSTATUS status = presence_status(device);
        if (status == STATUS_NO_MEMORY || status == STATUS_INSUFFICIENT_RESOURCES)
            return CR_OUT_OF_MEMORY;
        if (status == STATUS_NO_SUCH_DEVICE) {
            HKEY key = all ? open_enum(device, KEY_READ) : nullptr;
            if (!key)
                return CR_INVALID_DEVICE_ID;
            RegCloseKey(key);
        } else if (!NT_SUCCESS(status)) {
            return CR_FAILURE;
        }
    }

    MIME_PNP_REQUEST *r;
    NTSTATUS status = request(MIME_PNP_LIST_INTERFACES, 0, klass, device, &r);
    if (!NT_SUCCESS(status))
        return status == STATUS_NO_MEMORY || status == STATUS_INSUFFICIENT_RESOURCES ? CR_OUT_OF_MEMORY : CR_FAILURE;
    if (!all) {
        *out = r;
        return CR_SUCCESS;
    }

    ULONG extra;
    WCHAR *registered = registered_interfaces(klass, device, &extra);
    if (!registered) {
        DWORD error = GetLastError();
        HeapFree(GetProcessHeap(), 0, r);
        return error == ERROR_NOT_ENOUGH_MEMORY ? CR_OUT_OF_MEMORY : from_registry(error);
    }
    if (extra) {
        const ULONG limit = (UINT32_MAX - sizeof(*r)) / sizeof(WCHAR);
        MIME_PNP_REQUEST *grown = nullptr;
        if (extra <= limit - r->OutChars)
            grown = HeapReAlloc(GetProcessHeap(), 0, r, sizeof(*r) + (r->OutChars + extra) * sizeof(WCHAR));
        if (!grown) {
            HeapFree(GetProcessHeap(), 0, registered);
            HeapFree(GetProcessHeap(), 0, r);
            return CR_OUT_OF_MEMORY;
        }
        r = grown;
        for (PCWSTR p = registered; *p; p += lstrlenW(p) + 1) {
            PCWSTR q = r->Out;
            while (*q && lstrcmpiW(q, p))
                q += lstrlenW(q) + 1;
            if (*q)
                continue;
            ULONG n = (ULONG)lstrlenW(p) + 1;
            memcpy(r->Out + r->OutChars - 1, p, n * sizeof(WCHAR));
            r->OutChars += n;
            r->Out[r->OutChars - 1] = 0;
        }
    }
    HeapFree(GetProcessHeap(), 0, registered);
    *out = r;
    return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_List_SizeW(PULONG length, GUID *klass, PCWSTR device, ULONG flags)
{
    if (!length)
        return CR_INVALID_POINTER;
    MIME_PNP_REQUEST *r;
    CONFIGRET cr = interface_list(klass, device, flags, &r);
    if (cr)
        return cr;
    *length = r->OutChars;
    HeapFree(GetProcessHeap(), 0, r);
    return CR_SUCCESS;
}

static CONFIGRET interface_list_a(GUID *klass, PCSTR device, PSTR buffer, PULONG length, ULONG flags)
{
    WCHAR w[MAX_DEVICE_ID_LEN];
    if (device && !MultiByteToWideChar(CP_ACP, 0, device, -1, w, MAX_DEVICE_ID_LEN))
        return CR_INVALID_DEVICE_ID;
    MIME_PNP_REQUEST *r;
    CONFIGRET cr = interface_list(klass, device ? w : nullptr, flags, &r);
    if (cr)
        return cr;
    int bytes = 0;
    if (r->OutChars <= INT32_MAX)
        bytes = WideCharToMultiByte(CP_ACP, 0, r->Out, (int)r->OutChars, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0)
        cr = CR_FAILURE;
    else if (!buffer)
        *length = (ULONG)bytes;
    else if ((ULONG)bytes > *length)
        cr = CR_BUFFER_SMALL;
    else if (WideCharToMultiByte(CP_ACP, 0, r->Out, (int)r->OutChars, buffer, bytes, nullptr, nullptr) != bytes)
        cr = CR_FAILURE;
    if (cr && buffer)
        buffer[0] = 0;
    HeapFree(GetProcessHeap(), 0, r);
    return cr;
}

CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_List_SizeA(PULONG length, GUID *klass, PCSTR device, ULONG flags)
{
    if (!length)
        return CR_INVALID_POINTER;
    return interface_list_a(klass, device, nullptr, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_ListW(GUID *klass, PCWSTR device, PWSTR buffer, ULONG length,
                                                    ULONG flags)
{
    if (!buffer || !length)
        return CR_INVALID_POINTER;
    MIME_PNP_REQUEST *r;
    CONFIGRET cr = interface_list(klass, device, flags, &r);
    if (cr)
        return cr;
    if (r->OutChars > length) {
        buffer[0] = 0;
        cr = CR_BUFFER_SMALL;
    } else {
        memcpy(buffer, r->Out, r->OutChars * sizeof(WCHAR));
    }
    HeapFree(GetProcessHeap(), 0, r);
    return cr;
}

CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_ListA(GUID *klass, PCSTR device, PSTR buffer, ULONG length,
                                                    ULONG flags)
{
    if (!buffer || !length)
        return CR_INVALID_POINTER;
    return interface_list_a(klass, device, buffer, &length, flags);
}

/* looks up the interface's device, then reads that device's properties. */
CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_PropertyW(PCWSTR path, const DEVPROPKEY *key, DEVPROPTYPE *type,
                                                         PBYTE buffer, PULONG size, ULONG flags)
{
    if (!path || !key || !type || !size)
        return CR_INVALID_POINTER;
    BOOL handled;
    CONFIGRET own = InterfaceOwnProperty(path, key, type, buffer, size, &handled);
    if (handled)
        return own;
    MIME_PNP_REQUEST *r;
    if (!NT_SUCCESS(request(MIME_PNP_INTERFACE_DEVICE, 0, nullptr, path, &r)))
        return CR_NO_SUCH_DEVICE_INTERFACE;
    WCHAR device[MAX_DEVICE_ID_LEN];
    lstrcpynW(device, r->Out, RTL_NUMBER_OF(device));
    GUID iface_class = r->Class;
    HeapFree(GetProcessHeap(), 0, r);
    if (memcmp(&key->fmtid, &g_fmtid_hid_if, sizeof(GUID)) == 0)
        return query_hid_interface_prop(path, device, &iface_class, key, type, buffer, size);
    return CM_Get_DevNode_PropertyW(node_of(device), key, type, buffer, size, flags);
}

CMAPI DWORD WINAPI CM_MapCrToWin32Err(CONFIGRET cr, DWORD fallback)
{
    switch (cr) {
    case CR_SUCCESS:
        return ERROR_SUCCESS;
    case CR_OUT_OF_MEMORY:
        return ERROR_NOT_ENOUGH_MEMORY;
    case CR_INVALID_POINTER:
        return ERROR_INVALID_USER_BUFFER;
    case CR_INVALID_FLAG:
        return ERROR_INVALID_FLAGS;
    case CR_INVALID_DEVNODE:
    case CR_INVALID_DEVICE_ID:
        return ERROR_INVALID_DATA;
    case CR_NO_SUCH_DEVNODE:
    case CR_NO_SUCH_DEVICE_INTERFACE:
        return ERROR_NOT_FOUND;
    case CR_NO_SUCH_VALUE:
        return ERROR_NOT_FOUND;
    case CR_BUFFER_SMALL:
        return ERROR_INSUFFICIENT_BUFFER;
    case CR_REGISTRY_ERROR:
        return ERROR_REGISTRY_CORRUPT;
    case CR_NO_SUCH_REGISTRY_KEY:
        return ERROR_FILE_NOT_FOUND;
    default:
        return fallback;
    }
}

/* ------------------------------------------------------------------ device id lists */

#define CM_GETIDLIST_FILTER_NONE 0x0
#define CM_GETIDLIST_FILTER_ENUMERATOR 0x1
#define CM_GETIDLIST_FILTER_SERVICE 0x2
#define CM_GETIDLIST_FILTER_EJECTRELATIONS 0x4
#define CM_GETIDLIST_FILTER_REMOVALRELATIONS 0x8
#define CM_GETIDLIST_FILTER_POWERRELATIONS 0x10
#define CM_GETIDLIST_FILTER_BUSRELATIONS 0x20
#define CM_GETIDLIST_DONOTGENERATE 0x10000040
#define CM_GETIDLIST_FILTER_TRANSPORTRELATIONS 0x80
#define CM_GETIDLIST_FILTER_PRESENT 0x100
#define CM_GETIDLIST_FILTER_CLASS 0x200
#define CM_GETIDLIST_FILTER_BITS 0x100003FF

static BOOL value_is(PCWSTR id, PCWSTR name, PCWSTR wanted)
{
    HKEY key = open_enum(id, KEY_QUERY_VALUE);
    if (!key)
        return FALSE;
    WCHAR value[128];
    DWORD size = sizeof(value) - sizeof(WCHAR), type;
    BOOL match = !RegQueryValueExW(key, name, nullptr, &type, (BYTE *)value, &size) && type == REG_SZ &&
                 (value[size / sizeof(WCHAR)] = 0, !lstrcmpiW(value, wanted));
    RegCloseKey(key);
    return match;
}

static BOOL id_wanted(PCWSTR id, PCWSTR filter, ULONG flags)
{
    if (flags & CM_GETIDLIST_FILTER_ENUMERATOR) {
        int n = lstrlenW(filter);
        /* a bare enumerator matches its devices, a device id itself and its instances. */
        if (_wcsnicmp(id, filter, n) || (id[n] && id[n] != L'\\'))
            return FALSE;
    }
    if ((flags & CM_GETIDLIST_FILTER_SERVICE) && !value_is(id, L"Service", filter))
        return FALSE;
    if ((flags & CM_GETIDLIST_FILTER_CLASS) && !value_is(id, L"ClassGUID", filter))
        return FALSE;
    return TRUE;
}

/* a multi string of matching ids, the root first unless filtered out. */
static CONFIGRET id_list(PCWSTR filter, ULONG flags, PWSTR buffer, ULONG *length)
{
    if (flags & ~CM_GETIDLIST_FILTER_BITS)
        return CR_INVALID_FLAG;
    ULONG relations = flags & (CM_GETIDLIST_FILTER_EJECTRELATIONS | CM_GETIDLIST_FILTER_REMOVALRELATIONS |
                               CM_GETIDLIST_FILTER_POWERRELATIONS | CM_GETIDLIST_FILTER_BUSRELATIONS |
                               CM_GETIDLIST_FILTER_TRANSPORTRELATIONS);
    if ((flags & (CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_SERVICE | CM_GETIDLIST_FILTER_CLASS)) ||
        relations) {
        if (!filter || !filter[0])
            return CR_INVALID_POINTER;
    }
    MIME_PNP_REQUEST *r;
    if (!NT_SUCCESS(request(MIME_PNP_LIST_DEVICES, 0, nullptr, nullptr, &r)))
        return CR_FAILURE;
    ULONG used = 0, room = buffer ? *length : 0;
    CONFIGRET cr = CR_SUCCESS;
    BOOL with_root = !(flags & (CM_GETIDLIST_FILTER_SERVICE | CM_GETIDLIST_FILTER_CLASS)) && !relations &&
                     (!(flags & CM_GETIDLIST_FILTER_ENUMERATOR) || !lstrcmpiW(filter, L"HTREE"));
    static const WCHAR root[] = ROOT_ID;
    for (PCWSTR p = with_root ? root : r->Out; *p;) {
        BOOL wanted = p == root || (relations ? FALSE : id_wanted(p, filter, flags));
        if (wanted) {
            ULONG n = (ULONG)lstrlenW(p) + 1;
            if (buffer && used + n < room)
                memcpy(buffer + used, p, n * sizeof(WCHAR));
            else if (buffer)
                cr = CR_BUFFER_SMALL;
            used += n;
        }
        p = p == root ? r->Out : p + lstrlenW(p) + 1;
    }
    HeapFree(GetProcessHeap(), 0, r);
    if (buffer) {
        if (used < room)
            buffer[used] = 0;
        else
            cr = CR_BUFFER_SMALL;
    }
    *length = used + 1;
    return cr;
}

CMAPI CONFIGRET WINAPI CM_Get_Device_ID_List_SizeW(PULONG length, PCWSTR filter, ULONG flags)
{
    if (!length)
        return CR_INVALID_POINTER;
    return id_list(filter, flags, nullptr, length);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_ID_ListW(PCWSTR filter, PWCHAR buffer, ULONG length, ULONG flags)
{
    if (!buffer || !length)
        return CR_INVALID_POINTER;
    ULONG n = length;
    return id_list(filter, flags, buffer, &n);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_ID_List_SizeA(PULONG length, PCSTR filter, ULONG flags)
{
    WCHAR w[MAX_DEVICE_ID_LEN];
    if (filter)
        MultiByteToWideChar(CP_ACP, 0, filter, -1, w, MAX_DEVICE_ID_LEN);
    return CM_Get_Device_ID_List_SizeW(length, filter ? w : nullptr, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_ID_ListA(PCSTR filter, PCHAR buffer, ULONG length, ULONG flags)
{
    if (!buffer || !length)
        return CR_INVALID_POINTER;
    WCHAR w[MAX_DEVICE_ID_LEN];
    if (filter)
        MultiByteToWideChar(CP_ACP, 0, filter, -1, w, MAX_DEVICE_ID_LEN);
    PWSTR wide = HeapAlloc(GetProcessHeap(), 0, length * sizeof(WCHAR));
    if (!wide)
        return CR_OUT_OF_MEMORY;
    ULONG n = length;
    CONFIGRET cr = id_list(filter ? w : nullptr, flags, wide, &n);
    if (!cr)
        WideCharToMultiByte(CP_ACP, 0, wide, (int)n, buffer, (int)length, nullptr, nullptr);
    HeapFree(GetProcessHeap(), 0, wide);
    return cr;
}
