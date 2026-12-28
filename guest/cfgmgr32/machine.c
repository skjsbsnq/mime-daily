/*
 * machine handles and the calls that take one, and the devices and interfaces a program makes itself, which are keys
 * of the registry until a driver starts them.
 *
 * CM_Connect_MachineW gives a handle for no name, an empty name and the computer's
 * name with or without the leading backslashes, and CR_CALL_NOT_IMPLEMENTED for any other name, localhost and
 * addresses included. a call with such a handle or with none is the plain call.
 */
#define MIME_BUILD_CFGMGR32
#include <mime/nt.h>
#include <mime/ntapi.h>
#include <mime/pnp.h>
#include <mime/win32/cfgmgr32.h>
#include "cfgmgr32_private.h"

#define CLASS_PATH L"SYSTEM\\CurrentControlSet\\Control\\Class\\"
#define INTERFACE_CLASS_PATH L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses\\"
#define PROFILE_PATH L"SYSTEM\\CurrentControlSet\\Hardware Profiles\\"

#define CM_CREATE_DEVNODE_BITS 0x0000000F
#define CM_CREATE_DEVNODE_PHANTOM 0x00000002
#define CM_CREATE_DEVNODE_GENERATE_ID 0x00000004
#define CM_SET_DEVNODE_PROBLEM_BITS 0x00000001
#define CSCONFIGFLAG_BITS 0x00000007
#define MACHINE_SIGNATURE 0x4863614D

typedef struct MACHINE {
    ULONG Signature;
} MACHINE;

BOOL machine_local(void *machine)
{
    return !machine || ((MACHINE *)machine)->Signature == MACHINE_SIGNATURE;
}

CMAPI CONFIGRET WINAPI CM_Connect_MachineW(PCWSTR name, void **machine)
{
    if (!machine)
        return CR_INVALID_POINTER;
    *machine = nullptr;
    if (name && name[0]) {
        WCHAR local[MAX_COMPUTERNAME_LENGTH + 1];
        DWORD chars = RTL_NUMBER_OF(local);
        PCWSTR bare = name[0] == L'\\' && name[1] == L'\\' ? name + 2 : name;
        if (!GetComputerNameW(local, &chars) || lstrcmpiW(bare, local))
            return CR_CALL_NOT_IMPLEMENTED;
    }
    MACHINE *m = HeapAlloc(GetProcessHeap(), 0, sizeof(*m));
    if (!m)
        return CR_OUT_OF_MEMORY;
    m->Signature = MACHINE_SIGNATURE;
    *machine = m;
    return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Disconnect_Machine(void *machine)
{
    if (!machine || ((MACHINE *)machine)->Signature != MACHINE_SIGNATURE)
        return CR_INVALID_POINTER;
    ((MACHINE *)machine)->Signature = 0;
    HeapFree(GetProcessHeap(), 0, machine);
    return CR_SUCCESS;
}

/* ------------------------------------------------------------------ class names */

/* the Class value of the installer class. a class without a key, or without the value, has no name. */
CMAPI CONFIGRET WINAPI CM_Get_Class_NameW(GUID *klass, PWSTR buffer, PULONG length, ULONG flags)
{
    if (!klass || !buffer || !length)
        return CR_INVALID_POINTER;
    if (flags)
        return CR_INVALID_FLAG;
    WCHAR path[128] = CLASS_PATH, name[MAX_CLASS_NAME_LEN + 1];
    format_guid(klass, path + lstrlenW(path));
    DWORD bytes = sizeof(name);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, path, L"Class", RRF_RT_REG_SZ, nullptr, name, &bytes))
        return CR_NO_SUCH_REGISTRY_KEY;
    ULONG chars = (ULONG)lstrlenW(name) + 1, room = *length;
    *length = chars;
    if (room < chars) {
        if (room)
            buffer[0] = 0;
        return CR_BUFFER_SMALL;
    }
    memcpy(buffer, name, chars * sizeof(WCHAR));
    return CR_SUCCESS;
}

/* ------------------------------------------------------------------ hardware profile flags */

/* enumerator\device\instance, three parts that are not empty. */
static BOOL id_valid(PCWSTR id)
{
    if (!id || lstrlenW(id) >= MAX_DEVICE_ID_LEN)
        return FALSE;
    int parts = 1, run = 0;
    for (PCWSTR p = id; *p; p++) {
        if (*p == L'\\') {
            if (!run)
                return FALSE;
            parts++;
            run = 0;
        } else if (*p < L' ' || *p == L'/') {
            return FALSE;
        } else {
            run++;
        }
    }
    return parts == 3 && run;
}

/* the profile 0 is the current one, which is the only one a machine has since windows 8: 0001. */
static void profile_path(PCWSTR id, ULONG profile, WCHAR *path)
{
    lstrcpyW(path, PROFILE_PATH);
    WCHAR *p = path + lstrlenW(path);
    if (!profile)
        profile = 1;
    for (int i = 3; i >= 0; i--)
        *p++ = (WCHAR)(L'0' + profile / (i == 3 ? 1000 : i == 2 ? 100 : i == 1 ? 10 : 1) % 10);
    *p = 0;
    lstrcatW(path, L"\\System\\CurrentControlSet\\Enum\\");
    lstrcatW(path, id);
}

/* the CSConfigFlags value of the device in the profile. a device or a profile that has none answers 0. */
CMAPI CONFIGRET WINAPI CM_Get_HW_Prof_FlagsW(PWSTR id, ULONG profile, PULONG value, ULONG flags)
{
    if (!id || !value)
        return CR_INVALID_POINTER;
    if (flags)
        return CR_INVALID_FLAG;
    if (!id_valid(id))
        return CR_INVALID_DEVICE_ID;
    WCHAR path[MAX_DEVICE_ID_LEN + 128];
    profile_path(id, profile, path);
    DWORD data = 0, bytes = sizeof(data);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, path, L"CSConfigFlags", RRF_RT_REG_DWORD, nullptr, &data, &bytes))
        data = 0;
    *value = data;
    return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Set_HW_Prof_FlagsW(PWSTR id, ULONG profile, ULONG value, ULONG flags)
{
    if (!id)
        return CR_INVALID_POINTER;
    if (flags & ~1u)
        return CR_INVALID_FLAG;
    if (!id_valid(id))
        return CR_INVALID_DEVICE_ID;
    if (value & ~CSCONFIGFLAG_BITS)
        return CR_INVALID_DATA;
    WCHAR path[MAX_DEVICE_ID_LEN + 128];
    profile_path(id, profile, path);
    HKEY key;
    LSTATUS error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (error)
        return from_registry(error);
    error = RegSetValueExW(key, L"CSConfigFlags", 0, REG_DWORD, (const BYTE *)&value, sizeof(value));
    RegCloseKey(key);
    return from_registry(error);
}

/* ------------------------------------------------------------------ devices of the registry */

/*
 * a phantom device is its key under Enum with the value Phantom, as windows leaves it: CM_Locate_DevNode does not
 * find it under any flag, and the handle this call gives is the way to it. a device that is live comes from a driver
 * of the kernel, which a program cannot make here: that needs the privilege to load one, as on windows.
 */
CMAPI CONFIGRET WINAPI CM_Create_DevNodeW(PDEVINST devinst, PWSTR id, DEVINST parent, ULONG flags)
{
    if (!devinst)
        return CR_INVALID_POINTER;
    WCHAR generated[MAX_DEVICE_ID_LEN];
    if (id && (flags & CM_CREATE_DEVNODE_GENERATE_ID) && !(flags & ~CM_CREATE_DEVNODE_BITS)) {
        /* read, the header of the call: the id is the name of a device under the root, the first free instance of it. */
        if (!id[0] || lstrlenW(id) > MAX_DEVICE_ID_LEN - 16)
            return CR_INVALID_DEVICE_ID;
        for (PCWSTR p = id; *p; p++)
            if (*p == L'\\')
                return CR_INVALID_DEVICE_ID;
        for (ULONG n = 0; n < 10000; n++) {
            _snwprintf(generated, RTL_NUMBER_OF(generated), L"ROOT\\%ls\\%04u", id, n);
            HKEY taken = present(generated) ? nullptr : open_enum(generated, KEY_READ);
            if (!taken && !present(generated))
                break;
            if (taken)
                RegCloseKey(taken);
        }
        id = generated;
    }
    if (!id_valid(id))
        return CR_INVALID_DEVICE_ID;
    if (flags & ~CM_CREATE_DEVNODE_BITS)
        return CR_INVALID_FLAG;
    if (!id_of(parent))
        return CR_INVALID_DEVNODE;
    if (present(id))
        return CR_ALREADY_SUCH_DEVNODE;
    HKEY key = open_enum(id, KEY_READ);
    if (key) {
        RegCloseKey(key);
        return CR_ALREADY_SUCH_DEVNODE;
    }
    if (!(flags & CM_CREATE_DEVNODE_PHANTOM))
        return CR_ACCESS_DENIED;
    /* the keys under Enum are the system's: the kernel's plug and play manager makes this one, for an administrator. */
    MIME_PNP_REQUEST *r;
    NTSTATUS status = request(MIME_PNP_CREATE_PHANTOM, 0, nullptr, id, &r);
    if (!NT_SUCCESS(status))
        return status == STATUS_ACCESS_DENIED ? CR_ACCESS_DENIED
               : status == STATUS_OBJECT_NAME_COLLISION ? CR_ALREADY_SUCH_DEVNODE : CR_FAILURE;
    HeapFree(GetProcessHeap(), 0, r);
    *devinst = node_of(id);
    return *devinst ? CR_SUCCESS : CR_OUT_OF_MEMORY;
}

/* the problem of a live device is the kernel's to set. measured on windows 11: the root is refused. */
CMAPI CONFIGRET WINAPI CM_Set_DevNode_Problem(DEVINST devinst, ULONG problem, ULONG flags)
{
    if (flags & ~CM_SET_DEVNODE_PROBLEM_BITS)
        return CR_INVALID_FLAG;
    PCWSTR id = id_of(devinst);
    if (!id)
        return CR_INVALID_DEVNODE;
    if (!present(id))
        return CR_NO_SUCH_DEVNODE;
    return CR_ACCESS_DENIED;
}

/* ------------------------------------------------------------------ interfaces of the registry */

/* the link of a device in a class: \\?\ and the id with its separators as #, then the class and the reference. */
static void make_link(PCWSTR id, const GUID *klass, PCWSTR reference, WCHAR *link)
{
    lstrcpyW(link, L"\\\\?\\");
    WCHAR *p = link + 4;
    for (; *id; id++)
        *p++ = *id == L'\\' ? L'#' : *id;
    *p++ = L'#';
    format_guid(klass, p);
    for (; *p; p++)
        if (*p >= L'A' && *p <= L'F')
            *p = (WCHAR)(*p - L'A' + L'a');
    if (reference && reference[0]) {
        *p++ = L'\\';
        lstrcpyW(p, reference);
    }
}

/* the two keys of a link under DeviceClasses: the device's, and under it # and the reference. */
static BOOL link_keys(PCWSTR link, WCHAR *device_key, WCHAR *reference_key)
{
    PCWSTR brace = nullptr;
    for (PCWSTR p = link; *p; p++)
        if (*p == L'{')
            brace = p;
    GUID klass;
    if (!brace || lstrlenW(link) < 5 || link[0] != L'\\' || lstrlenW(link) > MAX_PATH || !parse_guid(brace, &klass))
        return FALSE;
    lstrcpyW(device_key, INTERFACE_CLASS_PATH);
    WCHAR *p = device_key + lstrlenW(device_key);
    memcpy(p, brace, (MAX_GUID_STRING_LEN - 1) * sizeof(WCHAR));
    p += MAX_GUID_STRING_LEN - 1;
    lstrcpyW(p, L"\\##?#");
    p += 5;
    for (PCWSTR q = link + 4; q < brace + MAX_GUID_STRING_LEN - 1; q++)
        *p++ = *q;
    *p = 0;
    lstrcpyW(reference_key, device_key);
    lstrcatW(reference_key, L"\\#");
    PCWSTR reference = brace + MAX_GUID_STRING_LEN - 1;
    if (*reference == L'\\')
        lstrcatW(reference_key, reference + 1);
    else if (*reference)
        return FALSE;
    return TRUE;
}

/*
 * registers an interface of a device in a class: the keys windows' plug and play manager writes, DeviceInstance on the
 * device's key and SymbolicLink on the key of the reference. the interface is not enabled, which is a driver's doing.
 */
CMAPI CONFIGRET WINAPI CM_Register_Device_InterfaceW(DEVINST devinst, GUID *klass, PCWSTR reference, PWSTR link,
                                                     PULONG length, ULONG flags)
{
    if (!klass || !link || !length)
        return CR_INVALID_POINTER;
    if (flags)
        return CR_INVALID_FLAG;
    PCWSTR id = id_of(devinst);
    if (!id)
        return CR_INVALID_DEVNODE;
    if (reference && lstrlenW(reference) > 64)
        return CR_INVALID_REFERENCE_STRING;
    for (PCWSTR p = reference; p && *p; p++)
        if (*p == L'\\' || *p == L'/')
            return CR_INVALID_REFERENCE_STRING;
    WCHAR made[MAX_PATH + 128], device_key[MAX_PATH + 256], reference_key[MAX_PATH + 256];
    make_link(id, klass, reference, made);
    ULONG chars = (ULONG)lstrlenW(made) + 1, room = *length;
    *length = chars;
    if (room < chars)
        return CR_BUFFER_SMALL;
    if (!link_keys(made, device_key, reference_key))
        return CR_FAILURE;
    HKEY key;
    LSTATUS error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, device_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (error)
        return from_registry(error);
    RegSetValueExW(key, L"DeviceInstance", 0, REG_SZ, (const BYTE *)id, (DWORD)((lstrlenW(id) + 1) * sizeof(WCHAR)));
    RegCloseKey(key);
    error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, reference_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (error)
        return from_registry(error);
    RegSetValueExW(key, L"SymbolicLink", 0, REG_SZ, (const BYTE *)made, chars * sizeof(WCHAR));
    RegCloseKey(key);
    memcpy(link, made, chars * sizeof(WCHAR));
    return CR_SUCCESS;
}

static BOOL key_empty(PCWSTR path)
{
    HKEY key;
    DWORD subkeys = 1;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key))
        return FALSE;
    RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(key);
    return !subkeys;
}

/* removes the registration: the key of the reference, then the device's and the class's when nothing is left in them. */
CMAPI CONFIGRET WINAPI CM_Unregister_Device_InterfaceW(PCWSTR link, ULONG flags)
{
    if (!link)
        return CR_INVALID_POINTER;
    if (flags)
        return CR_INVALID_FLAG;
    WCHAR device_key[MAX_PATH + 256], reference_key[MAX_PATH + 256];
    BOOL enabled;
    if (!link_keys(link, device_key, reference_key) || !interface_owner(link, nullptr, nullptr, &enabled))
        return CR_NO_SUCH_DEVICE_INTERFACE;
    /* an interface a driver holds enabled stays. */
    if (enabled)
        return CR_ACCESS_DENIED;
    LSTATUS error = RegDeleteTreeW(HKEY_LOCAL_MACHINE, reference_key);
    if (error)
        return error == ERROR_FILE_NOT_FOUND ? CR_NO_SUCH_DEVICE_INTERFACE : from_registry(error);
    if (key_empty(device_key) && RegDeleteKeyExW(HKEY_LOCAL_MACHINE, device_key, 0, 0) == ERROR_SUCCESS) {
        WCHAR *cut = device_key + lstrlenW(INTERFACE_CLASS_PATH) + MAX_GUID_STRING_LEN - 1;
        *cut = 0;
        if (key_empty(device_key))
            RegDeleteKeyExW(HKEY_LOCAL_MACHINE, device_key, 0, 0);
    }
    return CR_SUCCESS;
}

/* Return all registrations. Each caller filters duplicates against its own live snapshot.
 * A successful empty list has one nul. On failure return nullptr and set the last error. */
WCHAR *registered_interfaces(const GUID *klass, PCWSTR device, ULONG *chars)
{
    WCHAR path[128] = INTERFACE_CLASS_PATH;
    format_guid(klass, path + lstrlenW(path));
    *chars = 0;
    ULONG room = 1024, used = 0;
    WCHAR *list = HeapAlloc(GetProcessHeap(), 0, room * sizeof(WCHAR));
    if (!list) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }

    HKEY root, entry;
    LSTATUS error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &root);
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
        list[0] = 0;
        return list;
    }
    if (error)
        goto failed;
    for (DWORD i = 0;; i++) {
        WCHAR name[MAX_PATH + 64], instance[MAX_DEVICE_ID_LEN];
        DWORD n = RTL_NUMBER_OF(name);
        error = RegEnumKeyExW(root, i, name, &n, nullptr, nullptr, nullptr, nullptr);
        if (error == ERROR_NO_MORE_ITEMS)
            break;
        if (error)
            goto close_root;
        DWORD bytes = sizeof(instance);
        error = RegGetValueW(root, name, L"DeviceInstance", RRF_RT_REG_SZ, nullptr, instance, &bytes);
        /* Class metadata keys have no device instance. */
        if (error == ERROR_FILE_NOT_FOUND)
            continue;
        if (error)
            goto close_root;
        if (!bytes || bytes % sizeof(WCHAR) || bytes > sizeof(instance) || instance[bytes / sizeof(WCHAR) - 1] ||
            bytes != (lstrlenW(instance) + 1) * sizeof(WCHAR) || !id_valid(instance) ||
            (device && device[0] && lstrcmpiW(device, instance)))
            continue;

        /* Match the registration writer's class and instance encoding without
         * asking the live PnP provider for a second, possibly different list. */
        WCHAR expected[MAX_PATH + 128];
        make_link(instance, klass, nullptr, expected);
        if (n < 4 || name[0] != L'#' || name[1] != L'#' || name[2] != L'?' || name[3] != L'#' ||
            lstrcmpiW(name + 4, expected + 4))
            continue;
        error = RegOpenKeyExW(root, name, 0, KEY_READ, &entry);
        if (error)
            goto close_root;
        for (DWORD j = 0;; j++) {
            WCHAR reference[128], link[MAX_PATH + 128];
            n = RTL_NUMBER_OF(reference);
            error = RegEnumKeyExW(entry, j, reference, &n, nullptr, nullptr, nullptr, nullptr);
            if (error == ERROR_NO_MORE_ITEMS)
                break;
            if (error)
                goto close_entry;
            if (reference[0] != L'#' || n > 65)
                continue;
            PCWSTR ref = reference + 1;
            while (*ref && *ref != L'\\' && *ref != L'/')
                ref++;
            if (*ref)
                continue;
            bytes = sizeof(link);
            error = RegGetValueW(entry, reference, L"SymbolicLink", RRF_RT_REG_SZ, nullptr, link, &bytes);
            if (error)
                goto close_entry;
            make_link(instance, klass, reference + 1, expected);
            ULONG length = (ULONG)lstrlenW(expected) + 1;
            if (bytes != length * sizeof(WCHAR) || link[length - 1] || lstrcmpiW(link, expected))
                continue;

            const ULONG limit = UINT32_MAX / sizeof(WCHAR);
            if (length >= limit - used) {
                error = ERROR_NOT_ENOUGH_MEMORY;
                goto close_entry;
            }
            ULONG needed = used + length + 1;
            if (needed > room) {
                ULONG wanted = needed <= limit / 2 ? needed * 2 : needed;
                WCHAR *grown = HeapReAlloc(GetProcessHeap(), 0, list, wanted * sizeof(WCHAR));
                if (!grown) {
                    error = ERROR_NOT_ENOUGH_MEMORY;
                    goto close_entry;
                }
                list = grown;
                room = wanted;
            }
            memcpy(list + used, link, length * sizeof(WCHAR));
            used += length;
        }
        RegCloseKey(entry);
    }
    RegCloseKey(root);
    list[used] = 0;
    *chars = used;
    return list;

close_entry:
    RegCloseKey(entry);
close_root:
    RegCloseKey(root);
failed:
    HeapFree(GetProcessHeap(), 0, list);
    SetLastError(error);
    return nullptr;
}

/* ------------------------------------------------------------------ the calls with a machine handle */

#define LOCAL(machine)               \
    if (!machine_local(machine))     \
        return CR_INVALID_MACHINENAME

CMAPI CONFIGRET WINAPI CM_Create_DevNode_ExW(PDEVINST devinst, PWSTR id, DEVINST parent, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Create_DevNodeW(devinst, id, parent, flags);
}

CMAPI CONFIGRET WINAPI CM_Delete_DevNode_Key_Ex(DEVINST devinst, ULONG profile, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Delete_DevNode_Key(devinst, profile, flags);
}

CMAPI CONFIGRET WINAPI CM_Delete_Device_Interface_Key_ExW(PCWSTR path, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Delete_Device_Interface_KeyW(path, flags);
}

CMAPI CONFIGRET WINAPI CM_Enable_DevNode_Ex(DEVINST devinst, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Enable_DevNode(devinst, flags);
}

CMAPI CONFIGRET WINAPI CM_Enumerate_Classes_Ex(ULONG index, GUID *guid, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Enumerate_Classes(index, guid, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Class_Name_ExW(GUID *klass, PWSTR buffer, PULONG length, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Get_Class_NameW(klass, buffer, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Class_Property_ExW(const GUID *klass, const DEVPROPKEY *key, DEVPROPTYPE *type, PBYTE buffer,
                                                 PULONG size, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Get_Class_PropertyW(klass, key, type, buffer, size, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Class_Property_Keys_Ex(const GUID *klass, DEVPROPKEY *keys, PULONG count, ULONG flags,
                                                     void *machine)
{
    LOCAL(machine);
    return CM_Get_Class_Property_Keys(klass, keys, count, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_Property_ExW(DEVINST devinst, const DEVPROPKEY *key, DEVPROPTYPE *type, PBYTE buffer,
                                                   PULONG size, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Get_DevNode_PropertyW(devinst, key, type, buffer, size, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_Property_Keys_Ex(DEVINST devinst, DEVPROPKEY *keys, PULONG count, ULONG flags,
                                                       void *machine)
{
    LOCAL(machine);
    return CM_Get_DevNode_Property_Keys(devinst, keys, count, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_Status_Ex(PULONG status, PULONG problem, DEVINST devinst, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Get_DevNode_Status(status, problem, devinst, flags);
}





CMAPI CONFIGRET WINAPI CM_Get_Device_ID_List_ExW(PCWSTR filter, PWCHAR buffer, ULONG length, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Get_Device_ID_ListW(filter, buffer, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_ID_List_Size_ExW(PULONG length, PCWSTR filter, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Get_Device_ID_List_SizeW(length, filter, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_ID_Size_Ex(PULONG length, DEVINST devinst, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Get_Device_ID_Size(length, devinst, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_Alias_ExW(PCWSTR path, GUID *alias_class, PWSTR alias, PULONG length,
                                                         ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Get_Device_Interface_AliasW(path, alias_class, alias, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_Property_ExW(PCWSTR path, const DEVPROPKEY *key, DEVPROPTYPE *type,
                                                            PBYTE buffer, PULONG size, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Get_Device_Interface_PropertyW(path, key, type, buffer, size, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_Property_Keys_ExW(PCWSTR path, DEVPROPKEY *keys, PULONG count, ULONG flags,
                                                                 void *machine)
{
    LOCAL(machine);
    return CM_Get_Device_Interface_Property_KeysW(path, keys, count, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_HW_Prof_Flags_ExW(PWSTR id, ULONG profile, PULONG value, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Get_HW_Prof_FlagsW(id, profile, value, flags);
}

CMAPI CONFIGRET WINAPI CM_Locate_DevNode_ExW(PDEVINST devinst, PCWSTR id, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Locate_DevNodeW(devinst, id, flags);
}

CMAPI CONFIGRET WINAPI CM_Open_Class_Key_ExW(const GUID *klass, PCWSTR name, REGSAM access, DWORD disposition, HKEY *key,
                                             ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Open_Class_KeyW(klass, name, access, disposition, key, flags);
}

CMAPI CONFIGRET WINAPI CM_Open_DevNode_Key_Ex(DEVINST devinst, REGSAM access, ULONG profile, DWORD disposition, HKEY *key,
                                              ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Open_DevNode_Key(devinst, access, profile, disposition, key, flags);
}

CMAPI CONFIGRET WINAPI CM_Open_Device_Interface_Key_ExW(PCWSTR path, REGSAM access, DWORD disposition, HKEY *key,
                                                        ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Open_Device_Interface_KeyW(path, access, disposition, key, flags);
}

CMAPI CONFIGRET WINAPI CM_Query_And_Remove_SubTree_ExW(DEVINST devinst, PULONG veto_type, PWSTR veto_name, ULONG length,
                                                       ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Query_And_Remove_SubTreeW(devinst, veto_type, veto_name, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Register_Device_Interface_ExW(DEVINST devinst, GUID *klass, PCWSTR reference, PWSTR link,
                                                        PULONG length, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Register_Device_InterfaceW(devinst, klass, reference, link, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Set_Class_Property_ExW(const GUID *klass, const DEVPROPKEY *key, DEVPROPTYPE type, PBYTE buffer,
                                                 ULONG size, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Set_Class_PropertyW(klass, key, type, buffer, size, flags);
}

CMAPI CONFIGRET WINAPI CM_Set_DevNode_Problem_Ex(DEVINST devinst, ULONG problem, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Set_DevNode_Problem(devinst, problem, flags);
}

CMAPI CONFIGRET WINAPI CM_Set_DevNode_Property_ExW(DEVINST devinst, const DEVPROPKEY *key, DEVPROPTYPE type, PBYTE buffer,
                                                   ULONG size, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Set_DevNode_PropertyW(devinst, key, type, buffer, size, flags);
}

CMAPI CONFIGRET WINAPI CM_Set_DevNode_Registry_Property_ExW(DEVINST devinst, ULONG property, PVOID buffer, ULONG length,
                                                            ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Set_DevNode_Registry_PropertyW(devinst, property, buffer, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Set_Device_Interface_Property_ExW(PCWSTR path, const DEVPROPKEY *key, DEVPROPTYPE type,
                                                            PBYTE buffer, ULONG size, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Set_Device_Interface_PropertyW(path, key, type, buffer, size, flags);
}

CMAPI CONFIGRET WINAPI CM_Set_HW_Prof_Flags_ExW(PWSTR id, ULONG profile, ULONG value, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Set_HW_Prof_FlagsW(id, profile, value, flags);
}

CMAPI CONFIGRET WINAPI CM_Setup_DevNode_Ex(DEVINST devinst, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Setup_DevNode(devinst, flags);
}

CMAPI CONFIGRET WINAPI CM_Uninstall_DevNode_Ex(DEVINST devinst, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Uninstall_DevNode(devinst, flags);
}

CMAPI CONFIGRET WINAPI CM_Unregister_Device_Interface_ExW(PCWSTR link, ULONG flags, void *machine)
{
    LOCAL(machine);
    return CM_Unregister_Device_InterfaceW(link, flags);
}

/* --------------------------------------- ansi, ex, and extended cm apis */

#ifndef CR_NO_MORE_HW_PROFILES
#define CR_NO_MORE_HW_PROFILES 0x00000023
#endif
#ifndef CR_NO_SUCH_VALUE
#define CR_NO_SUCH_VALUE 0x00000025
#endif

#define CM_ADD_ID_HARDWARE 0x00000000u
#define CM_ADD_ID_COMPATIBLE 0x00000001u
#define CM_ADD_ID_BITS 0x00000001u

#define CM_GLOBAL_STATE_CAN_DO_UI 0x00000001u
#define CM_GLOBAL_STATE_ON_BIG_STACK 0x00000002u
#define CM_GLOBAL_STATE_SERVICES_AVAILABLE 0x00000004u

#define MAX_PROFILE_LEN 80

typedef struct _HWPROFILEINFO_A {
  ULONG HWPI_ulHWProfile;
  CHAR HWPI_szFriendlyName[MAX_PROFILE_LEN];
  DWORD HWPI_dwFlags;
} HWPROFILEINFO_A, *PHWPROFILEINFO_A;

typedef struct _HWPROFILEINFO_W {
  ULONG HWPI_ulHWProfile;
  WCHAR HWPI_szFriendlyName[MAX_PROFILE_LEN];
  DWORD HWPI_dwFlags;
} HWPROFILEINFO_W, *PHWPROFILEINFO_W;

static BOOL ansi_to_wide_scratch(
  PCSTR src,
  WCHAR *scratch,
  int scratch_chars,
  PWSTR *out
) {
  if (!src) {
    *out = nullptr;
    return TRUE;
  }

  int n = MultiByteToWideChar(CP_ACP, 0, src, -1, scratch, scratch_chars);
  if (n > 0) {
    *out = scratch;
    return TRUE;
  }

  if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
    return FALSE;
  }

  int need = MultiByteToWideChar(CP_ACP, 0, src, -1, nullptr, 0);
  if (need <= 0) {
    return FALSE;
  }

  PWSTR heap = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)need * sizeof(WCHAR));
  if (!heap) {
    return FALSE;
  }

  if (!MultiByteToWideChar(CP_ACP, 0, src, -1, heap, need)) {
    HeapFree(GetProcessHeap(), 0, heap);
    return FALSE;
  }

  *out = heap;
  return TRUE;
}

static void free_scratch(PWSTR ptr, WCHAR *scratch)
{
  if (ptr && ptr != scratch) {
    HeapFree(GetProcessHeap(), 0, ptr);
  }
}

static CONFIGRET copy_wide_to_ansi_counted(
  PCWSTR src,
  PSTR dst,
  PULONG length
) {
  int need = WideCharToMultiByte(
    CP_ACP, 0, src, -1, nullptr, 0, nullptr, nullptr
  );
  if (need <= 0) {
    return CR_FAILURE;
  }

  ULONG room = *length;
  *length = (ULONG)need;
  if (!dst || room < (ULONG)need) {
    if (dst && room) {
      dst[0] = 0;
    }

    return CR_BUFFER_SMALL;
  }

  WideCharToMultiByte(CP_ACP, 0, src, -1, dst, (int)room, nullptr, nullptr);
  return CR_SUCCESS;
}

static CONFIGRET convert_reg_prop_w_to_a(
  ULONG kind,
  const BYTE *wide,
  ULONG wbytes,
  PVOID buffer,
  PULONG length
) {
  if (kind != REG_SZ && kind != REG_EXPAND_SZ && kind != REG_MULTI_SZ) {
    ULONG room = buffer ? *length : 0;
    *length = wbytes;
    if (!buffer || room < wbytes) {
      return CR_BUFFER_SMALL;
    }

    if (wbytes) {
      memcpy(buffer, wide, wbytes);
    }

    return CR_SUCCESS;
  }

  int wchars = (int)(wbytes / sizeof(WCHAR));
  int need = wchars
    ? WideCharToMultiByte(
        CP_ACP, 0, (PCWSTR)wide, wchars, nullptr, 0, nullptr, nullptr
      )
    : 0;
  ULONG room = buffer ? *length : 0;
  *length = (ULONG)need;
  if (!buffer || room < (ULONG)need) {
    return CR_BUFFER_SMALL;
  }

  if (need) {
    WideCharToMultiByte(
      CP_ACP, 0, (PCWSTR)wide, wchars, buffer, (int)room, nullptr, nullptr
    );
  }

  return CR_SUCCESS;
}

static BOOL is_string_drp(ULONG prop)
{
  return prop == CM_DRP_DEVICEDESC || prop == CM_DRP_HARDWAREID ||
         prop == CM_DRP_COMPATIBLEIDS || prop == CM_DRP_SERVICE ||
         prop == CM_DRP_CLASS || prop == CM_DRP_CLASSGUID ||
         prop == CM_DRP_DRIVER || prop == CM_DRP_MFG ||
         prop == CM_DRP_FRIENDLYNAME || prop == CM_DRP_LOCATION_INFORMATION ||
         prop == CM_DRP_PHYSICAL_DEVICE_OBJECT_NAME ||
         prop == CM_DRP_UPPERFILTERS || prop == CM_DRP_LOWERFILTERS ||
         prop == CM_DRP_ENUMERATOR_NAME;
}

CMAPI CONFIGRET WINAPI CM_Connect_MachineA(PCSTR name, void **machine)
{
  WCHAR scratch[260];
  PWSTR wide = nullptr;
  if (!ansi_to_wide_scratch(name, scratch, RTL_NUMBER_OF(scratch), &wide)) {
    return CR_OUT_OF_MEMORY;
  }

  CONFIGRET cr = CM_Connect_MachineW(wide, machine);
  free_scratch(wide, scratch);
  return cr;
}

CMAPI CONFIGRET WINAPI CM_Create_DevNodeA(
  PDEVINST devinst,
  PSTR id,
  DEVINST parent,
  ULONG flags
) {
  WCHAR scratch[260];
  PWSTR wide = nullptr;
  if (!ansi_to_wide_scratch(id, scratch, RTL_NUMBER_OF(scratch), &wide)) {
    return CR_OUT_OF_MEMORY;
  }

  CONFIGRET cr = CM_Create_DevNodeW(devinst, wide, parent, flags);
  free_scratch(wide, scratch);
  return cr;
}

CMAPI CONFIGRET WINAPI CM_Create_DevNode_ExA(
  PDEVINST devinst,
  PSTR id,
  DEVINST parent,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Create_DevNodeA(devinst, id, parent, flags);
}

CMAPI CONFIGRET WINAPI CM_Delete_Class_Key_Ex(
  const GUID *klass,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Delete_Class_Key(klass, flags);
}

CMAPI CONFIGRET WINAPI CM_Delete_Device_Interface_KeyA(
  PCSTR path,
  ULONG flags
) {
  if (!path) {
    return CR_INVALID_POINTER;
  }

  WCHAR scratch[260];
  PWSTR wide = nullptr;
  if (!ansi_to_wide_scratch(path, scratch, RTL_NUMBER_OF(scratch), &wide)) {
    return CR_OUT_OF_MEMORY;
  }

  CONFIGRET cr = CM_Delete_Device_Interface_KeyW(wide, flags);
  free_scratch(wide, scratch);
  return cr;
}

CMAPI CONFIGRET WINAPI CM_Delete_Device_Interface_Key_ExA(
  PCSTR path,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Delete_Device_Interface_KeyA(path, flags);
}

CMAPI CONFIGRET WINAPI CM_Disable_DevNode_Ex(
  DEVINST devinst,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Disable_DevNode(devinst, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Child_Ex(
  PDEVINST out,
  DEVINST devinst,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Child(out, devinst, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Depth_Ex(
  PULONG depth,
  DEVINST devinst,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Depth(depth, devinst, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Sibling_Ex(
  PDEVINST out,
  DEVINST devinst,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Sibling(out, devinst, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Class_NameA(
  GUID *klass,
  PSTR buffer,
  PULONG length,
  ULONG flags
) {
  if (!klass || !buffer || !length) {
    return CR_INVALID_POINTER;
  }

  WCHAR name[MAX_CLASS_NAME_LEN + 1];
  ULONG chars = RTL_NUMBER_OF(name);
  CONFIGRET cr = CM_Get_Class_NameW(klass, name, &chars, flags);
  if (cr) {
    return cr;
  }

  return copy_wide_to_ansi_counted(name, buffer, length);
}

CMAPI CONFIGRET WINAPI CM_Get_Class_Name_ExA(
  GUID *klass,
  PSTR buffer,
  PULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Class_NameA(klass, buffer, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Class_Key_NameW(
  GUID *klass,
  PWSTR name,
  PULONG length,
  ULONG flags
) {
  if (!klass || !name || !length) {
    return CR_INVALID_POINTER;
  }

  if (flags) {
    return CR_INVALID_FLAG;
  }

  WCHAR guid_str[MAX_GUID_STRING_LEN];
  format_guid(klass, guid_str);
  ULONG need = MAX_GUID_STRING_LEN;
  ULONG room = *length;
  *length = need;

  if (room < need) {
    if (room) {
      name[0] = 0;
    }

    return CR_BUFFER_SMALL;
  }

  memcpy(name, guid_str, need * sizeof(WCHAR));
  return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Get_Class_Key_NameA(
  GUID *klass,
  PSTR name,
  PULONG length,
  ULONG flags
) {
  if (!klass || !name || !length) {
    return CR_INVALID_POINTER;
  }

  WCHAR wide[MAX_GUID_STRING_LEN];
  ULONG wlen = RTL_NUMBER_OF(wide);
  CONFIGRET cr = CM_Get_Class_Key_NameW(klass, wide, &wlen, flags);
  if (cr) {
    return cr;
  }

  return copy_wide_to_ansi_counted(wide, name, length);
}

CMAPI CONFIGRET WINAPI CM_Get_Class_Key_Name_ExW(
  GUID *klass,
  PWSTR name,
  PULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Class_Key_NameW(klass, name, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Class_Key_Name_ExA(
  GUID *klass,
  PSTR name,
  PULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Class_Key_NameA(klass, name, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Class_Registry_PropertyA(
  const GUID *klass,
  ULONG property,
  PULONG type,
  PVOID buffer,
  PULONG length,
  ULONG flags,
  void *machine
) {
  if (!length) {
    return CR_INVALID_POINTER;
  }

  BYTE stack_buf[512];
  BYTE *wide = stack_buf;
  ULONG wbytes = sizeof(stack_buf);
  ULONG kind = 0;

  CONFIGRET cr = CM_Get_Class_Registry_PropertyW(
    klass, property, &kind, wide, &wbytes, flags, machine
  );
  if (cr == CR_BUFFER_SMALL) {
    wide = HeapAlloc(GetProcessHeap(), 0, wbytes);
    if (!wide) {
      return CR_OUT_OF_MEMORY;
    }

    cr = CM_Get_Class_Registry_PropertyW(
      klass, property, &kind, wide, &wbytes, flags, machine
    );
  }

  if (cr) {
    if (wide != stack_buf) {
      HeapFree(GetProcessHeap(), 0, wide);
    }

    return cr;
  }

  if (type) {
    *type = kind;
  }

  cr = convert_reg_prop_w_to_a(kind, wide, wbytes, buffer, length);
  if (wide != stack_buf) {
    HeapFree(GetProcessHeap(), 0, wide);
  }

  return cr;
}

CMAPI CONFIGRET WINAPI CM_Set_Class_Registry_PropertyA(
  const GUID *klass,
  ULONG property,
  PVOID buffer,
  ULONG length,
  ULONG flags,
  void *machine
) {
  if (!buffer || !length || !is_string_drp(property)) {
    return CM_Set_Class_Registry_PropertyW(
      klass, property, buffer, length, flags, machine
    );
  }

  WCHAR scratch[260];
  int need = MultiByteToWideChar(
    CP_ACP, 0, (PCSTR)buffer, (int)length, nullptr, 0
  );
  if (need <= 0) {
    return CR_INVALID_DATA;
  }

  PWSTR wide = need <= (int)RTL_NUMBER_OF(scratch)
    ? scratch
    : HeapAlloc(GetProcessHeap(), 0, (SIZE_T)need * sizeof(WCHAR));
  if (!wide) {
    return CR_OUT_OF_MEMORY;
  }

  MultiByteToWideChar(CP_ACP, 0, (PCSTR)buffer, (int)length, wide, need);
  CONFIGRET cr = CM_Set_Class_Registry_PropertyW(
    klass, property, wide, (ULONG)need * sizeof(WCHAR), flags, machine
  );
  free_scratch(wide, scratch);
  return cr;
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_Registry_Property_ExA(
  DEVINST devinst,
  ULONG property,
  PULONG type,
  PVOID buffer,
  PULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_DevNode_Registry_PropertyA(
    devinst, property, type, buffer, length, flags
  );
}

CMAPI CONFIGRET WINAPI CM_Set_DevNode_Registry_PropertyA(
  DEVINST devinst,
  ULONG property,
  PVOID buffer,
  ULONG length,
  ULONG flags
) {
  if (!buffer || !length || !is_string_drp(property)) {
    return CM_Set_DevNode_Registry_PropertyW(
      devinst, property, buffer, length, flags
    );
  }

  WCHAR scratch[260];
  int need = MultiByteToWideChar(
    CP_ACP, 0, (PCSTR)buffer, (int)length, nullptr, 0
  );
  if (need <= 0) {
    return CR_INVALID_DATA;
  }

  PWSTR wide = need <= (int)RTL_NUMBER_OF(scratch)
    ? scratch
    : HeapAlloc(GetProcessHeap(), 0, (SIZE_T)need * sizeof(WCHAR));
  if (!wide) {
    return CR_OUT_OF_MEMORY;
  }

  MultiByteToWideChar(CP_ACP, 0, (PCSTR)buffer, (int)length, wide, need);
  CONFIGRET cr = CM_Set_DevNode_Registry_PropertyW(
    devinst, property, wide, (ULONG)need * sizeof(WCHAR), flags
  );
  free_scratch(wide, scratch);
  return cr;
}

CMAPI CONFIGRET WINAPI CM_Set_DevNode_Registry_Property_ExA(
  DEVINST devinst,
  ULONG property,
  PVOID buffer,
  ULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Set_DevNode_Registry_PropertyA(
    devinst, property, buffer, length, flags
  );
}

CMAPI CONFIGRET WINAPI CM_Get_Device_ID_List_ExA(
  PCSTR filter,
  PCHAR buffer,
  ULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Device_ID_ListA(filter, buffer, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_ID_List_Size_ExA(
  PULONG length,
  PCSTR filter,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Device_ID_List_SizeA(length, filter, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_AliasA(
  PCSTR path,
  GUID *alias_class,
  PSTR alias,
  PULONG length,
  ULONG flags
) {
  if (!path || !alias_class || !length) {
    return CR_INVALID_POINTER;
  }

  WCHAR path_scratch[260];
  PWSTR path_w = nullptr;
  if (!ansi_to_wide_scratch(
        path, path_scratch, RTL_NUMBER_OF(path_scratch), &path_w
      )) {
    return CR_OUT_OF_MEMORY;
  }

  WCHAR out_w[MAX_PATH + 128];
  ULONG wlen = RTL_NUMBER_OF(out_w);
  CONFIGRET cr = CM_Get_Device_Interface_AliasW(
    path_w, alias_class, out_w, &wlen, flags
  );
  free_scratch(path_w, path_scratch);
  if (cr) {
    return cr;
  }

  return copy_wide_to_ansi_counted(out_w, alias, length);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_Alias_ExA(
  PCSTR path,
  GUID *alias_class,
  PSTR alias,
  PULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Device_Interface_AliasA(
    path, alias_class, alias, length, flags
  );
}

CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_List_ExA(
  GUID *klass,
  PCSTR device,
  PSTR buffer,
  ULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Device_Interface_ListA(klass, device, buffer, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Device_Interface_List_Size_ExA(
  PULONG length,
  GUID *klass,
  PCSTR device,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Device_Interface_List_SizeA(length, klass, device, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_HW_Prof_FlagsA(
  PSTR id,
  ULONG profile,
  PULONG value,
  ULONG flags
) {
  WCHAR scratch[260];
  PWSTR wide = nullptr;
  if (!ansi_to_wide_scratch(id, scratch, RTL_NUMBER_OF(scratch), &wide)) {
    return CR_OUT_OF_MEMORY;
  }

  CONFIGRET cr = CM_Get_HW_Prof_FlagsW(wide, profile, value, flags);
  free_scratch(wide, scratch);
  return cr;
}

CMAPI CONFIGRET WINAPI CM_Get_HW_Prof_Flags_ExA(
  PSTR id,
  ULONG profile,
  PULONG value,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_HW_Prof_FlagsA(id, profile, value, flags);
}

CMAPI CONFIGRET WINAPI CM_Set_HW_Prof_FlagsA(
  PSTR id,
  ULONG profile,
  ULONG value,
  ULONG flags
) {
  WCHAR scratch[260];
  PWSTR wide = nullptr;
  if (!ansi_to_wide_scratch(id, scratch, RTL_NUMBER_OF(scratch), &wide)) {
    return CR_OUT_OF_MEMORY;
  }

  CONFIGRET cr = CM_Set_HW_Prof_FlagsW(wide, profile, value, flags);
  free_scratch(wide, scratch);
  return cr;
}

CMAPI CONFIGRET WINAPI CM_Set_HW_Prof_Flags_ExA(
  PSTR id,
  ULONG profile,
  ULONG value,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Set_HW_Prof_FlagsA(id, profile, value, flags);
}

CMAPI CONFIGRET WINAPI CM_Locate_DevNode_ExA(
  PDEVINST devinst,
  PCSTR id,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Locate_DevNodeA(devinst, id, flags);
}

CMAPI CONFIGRET WINAPI CM_Open_Class_KeyA(
  const GUID *klass,
  PCSTR name,
  REGSAM access,
  DWORD disposition,
  HKEY *key,
  ULONG flags
) {
  WCHAR scratch[260];
  PWSTR wide = nullptr;
  if (!ansi_to_wide_scratch(name, scratch, RTL_NUMBER_OF(scratch), &wide)) {
    return CR_OUT_OF_MEMORY;
  }

  CONFIGRET cr = CM_Open_Class_KeyW(
    klass, wide, access, disposition, key, flags
  );
  free_scratch(wide, scratch);
  return cr;
}

CMAPI CONFIGRET WINAPI CM_Open_Class_Key_ExA(
  const GUID *klass,
  PCSTR name,
  REGSAM access,
  DWORD disposition,
  HKEY *key,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Open_Class_KeyA(klass, name, access, disposition, key, flags);
}

CMAPI CONFIGRET WINAPI CM_Open_Device_Interface_KeyA(
  PCSTR path,
  REGSAM access,
  DWORD disposition,
  HKEY *key,
  ULONG flags
) {
  if (!path) {
    return CR_INVALID_POINTER;
  }

  WCHAR scratch[260];
  PWSTR wide = nullptr;
  if (!ansi_to_wide_scratch(path, scratch, RTL_NUMBER_OF(scratch), &wide)) {
    return CR_OUT_OF_MEMORY;
  }

  CONFIGRET cr = CM_Open_Device_Interface_KeyW(
    wide, access, disposition, key, flags
  );
  free_scratch(wide, scratch);
  return cr;
}

CMAPI CONFIGRET WINAPI CM_Open_Device_Interface_Key_ExA(
  PCSTR path,
  REGSAM access,
  DWORD disposition,
  HKEY *key,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Open_Device_Interface_KeyA(
    path, access, disposition, key, flags
  );
}

CMAPI CONFIGRET WINAPI CM_Query_And_Remove_SubTreeA(
  DEVINST devinst,
  PULONG veto_type,
  PSTR veto_name,
  ULONG length,
  ULONG flags
) {
  WCHAR wveto[MAX_PATH] = {0};
  CONFIGRET cr = CM_Query_And_Remove_SubTreeW(
    devinst, veto_type, veto_name ? wveto : nullptr,
    veto_name ? RTL_NUMBER_OF(wveto) : 0, flags
  );
  if (veto_name && length) {
    WideCharToMultiByte(
      CP_ACP, 0, wveto, -1, veto_name, (int)length, nullptr, nullptr
    );
  }

  return cr;
}

CMAPI CONFIGRET WINAPI CM_Query_And_Remove_SubTree_ExA(
  DEVINST devinst,
  PULONG veto_type,
  PSTR veto_name,
  ULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Query_And_Remove_SubTreeA(
    devinst, veto_type, veto_name, length, flags
  );
}

CMAPI CONFIGRET WINAPI CM_Register_Device_InterfaceA(
  DEVINST devinst,
  GUID *klass,
  PCSTR reference,
  PSTR link,
  PULONG length,
  ULONG flags
) {
  if (!klass || !link || !length) {
    return CR_INVALID_POINTER;
  }

  WCHAR ref_scratch[260];
  PWSTR ref_w = nullptr;
  if (!ansi_to_wide_scratch(
        reference, ref_scratch, RTL_NUMBER_OF(ref_scratch), &ref_w
      )) {
    return CR_OUT_OF_MEMORY;
  }

  WCHAR out_w[MAX_PATH + 128];
  ULONG wlen = RTL_NUMBER_OF(out_w);
  CONFIGRET cr = CM_Register_Device_InterfaceW(
    devinst, klass, ref_w, out_w, &wlen, flags
  );
  free_scratch(ref_w, ref_scratch);
  if (cr) {
    return cr;
  }

  return copy_wide_to_ansi_counted(out_w, link, length);
}

CMAPI CONFIGRET WINAPI CM_Register_Device_Interface_ExA(
  DEVINST devinst,
  GUID *klass,
  PCSTR reference,
  PSTR link,
  PULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Register_Device_InterfaceA(
    devinst, klass, reference, link, length, flags
  );
}

CMAPI CONFIGRET WINAPI CM_Unregister_Device_InterfaceA(
  PCSTR link,
  ULONG flags
) {
  if (!link) {
    return CR_INVALID_POINTER;
  }

  WCHAR scratch[260];
  PWSTR wide = nullptr;
  if (!ansi_to_wide_scratch(link, scratch, RTL_NUMBER_OF(scratch), &wide)) {
    return CR_OUT_OF_MEMORY;
  }

  CONFIGRET cr = CM_Unregister_Device_InterfaceW(wide, flags);
  free_scratch(wide, scratch);
  return cr;
}

CMAPI CONFIGRET WINAPI CM_Unregister_Device_Interface_ExA(
  PCSTR link,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Unregister_Device_InterfaceA(link, flags);
}

CMAPI DWORD WINAPI CM_MapCrToSpErr(CONFIGRET cr, DWORD fallback)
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
      return 0xE000020Bu;
    case CR_NO_SUCH_DEVNODE:
      return 0xE000020Bu;
    case CR_NO_SUCH_DEVICE_INTERFACE:
      return 0xE0000222u;
    case CR_ALREADY_SUCH_DEVNODE:
      return 0xE0000201u;
    case CR_NO_SUCH_VALUE:
      return 0xE000020Du;
    case CR_BUFFER_SMALL:
      return ERROR_INSUFFICIENT_BUFFER;
    case CR_INVALID_DATA:
      return ERROR_INVALID_DATA;
    case CR_ACCESS_DENIED:
      return ERROR_ACCESS_DENIED;
    case CR_CALL_NOT_IMPLEMENTED:
      return ERROR_CALL_NOT_IMPLEMENTED;
    case CR_NO_SUCH_REGISTRY_KEY:
      return 0xE0000204u;
    case CR_INVALID_PROPERTY:
      return 0xE0000209u;
    case CR_INVALID_MACHINENAME:
      return 0xE0000223u;
    case CR_INVALID_REFERENCE_STRING:
      return 0xE0000229u;
    default:
      return fallback;
  }
}

CMAPI CONFIGRET WINAPI CM_Add_IDW(DEVINST devinst, PWSTR id, ULONG flags)
{
  if (!id) {
    return CR_INVALID_POINTER;
  }

  if (flags & ~CM_ADD_ID_BITS) {
    return CR_INVALID_FLAG;
  }

  PCWSTR dev_id = id_of(devinst);
  if (!dev_id) {
    return CR_INVALID_DEVNODE;
  }

  HKEY key = open_enum(dev_id, KEY_QUERY_VALUE | KEY_SET_VALUE);
  if (!key) {
    return CR_NO_SUCH_DEVNODE;
  }

  PCWSTR val_name = (flags & CM_ADD_ID_COMPATIBLE)
    ? L"CompatibleIDs"
    : L"HardwareID";

  WCHAR existing[1024] = {0};
  DWORD bytes = sizeof(existing) - 2 * sizeof(WCHAR);
  DWORD reg_type = 0;
  ULONG used_chars = 0;

  if (RegQueryValueExW(
        key, val_name, nullptr, &reg_type, (BYTE *)existing, &bytes
      ) == ERROR_SUCCESS && reg_type == REG_MULTI_SZ) {
    for (PCWSTR p = existing; *p; p += lstrlenW(p) + 1) {
      if (!lstrcmpiW(p, id)) {
        RegCloseKey(key);
        return CR_SUCCESS;
      }

      used_chars = (ULONG)(p - existing) + (ULONG)lstrlenW(p) + 1;
    }
  }

  ULONG add_chars = (ULONG)lstrlenW(id) + 1;
  if (used_chars + add_chars + 1 > RTL_NUMBER_OF(existing)) {
    RegCloseKey(key);
    return CR_OUT_OF_MEMORY;
  }

  memcpy(existing + used_chars, id, add_chars * sizeof(WCHAR));
  existing[used_chars + add_chars] = 0;
  DWORD total = (used_chars + add_chars + 1) * (DWORD)sizeof(WCHAR);
  LSTATUS st = RegSetValueExW(
    key, val_name, 0, REG_MULTI_SZ, (const BYTE *)existing, total
  );
  RegCloseKey(key);
  return from_registry(st);
}

CMAPI CONFIGRET WINAPI CM_Add_IDA(DEVINST devinst, PSTR id, ULONG flags)
{
  if (!id) {
    return CR_INVALID_POINTER;
  }

  WCHAR scratch[260];
  PWSTR wide = nullptr;
  if (!ansi_to_wide_scratch(id, scratch, RTL_NUMBER_OF(scratch), &wide)) {
    return CR_OUT_OF_MEMORY;
  }

  CONFIGRET cr = CM_Add_IDW(devinst, wide, flags);
  free_scratch(wide, scratch);
  return cr;
}

CMAPI CONFIGRET WINAPI CM_Add_ID_ExW(
  DEVINST devinst,
  PWSTR id,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Add_IDW(devinst, id, flags);
}

CMAPI CONFIGRET WINAPI CM_Add_ID_ExA(
  DEVINST devinst,
  PSTR id,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Add_IDA(devinst, id, flags);
}

CMAPI CONFIGRET WINAPI CM_Enumerate_EnumeratorsW(
  ULONG index,
  PWSTR buffer,
  PULONG length,
  ULONG flags
) {
  if (!buffer || !length) {
    return CR_INVALID_POINTER;
  }

  if (flags) {
    return CR_INVALID_FLAG;
  }

  HKEY root = nullptr;
  LSTATUS st = RegOpenKeyExW(
    HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum",
    0, KEY_ENUMERATE_SUB_KEYS, &root
  );
  if (st != ERROR_SUCCESS) {
    return CR_NO_SUCH_VALUE;
  }

  WCHAR name[MAX_DEVICE_ID_LEN];
  DWORD chars = RTL_NUMBER_OF(name);
  st = RegEnumKeyExW(
    root, index, name, &chars, nullptr, nullptr, nullptr, nullptr
  );
  RegCloseKey(root);

  if (st == ERROR_NO_MORE_ITEMS) {
    return CR_NO_SUCH_VALUE;
  }

  if (st != ERROR_SUCCESS) {
    return from_registry(st);
  }

  ULONG need = chars + 1;
  ULONG room = *length;
  *length = need;
  if (room < need) {
    if (room) {
      buffer[0] = 0;
    }

    return CR_BUFFER_SMALL;
  }

  memcpy(buffer, name, need * sizeof(WCHAR));
  return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Enumerate_EnumeratorsA(
  ULONG index,
  PSTR buffer,
  PULONG length,
  ULONG flags
) {
  if (!buffer || !length) {
    return CR_INVALID_POINTER;
  }

  WCHAR name[MAX_DEVICE_ID_LEN];
  ULONG wlen = RTL_NUMBER_OF(name);
  CONFIGRET cr = CM_Enumerate_EnumeratorsW(index, name, &wlen, flags);
  if (cr) {
    return cr;
  }

  return copy_wide_to_ansi_counted(name, buffer, length);
}

CMAPI CONFIGRET WINAPI CM_Enumerate_Enumerators_ExW(
  ULONG index,
  PWSTR buffer,
  PULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Enumerate_EnumeratorsW(index, buffer, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Enumerate_Enumerators_ExA(
  ULONG index,
  PSTR buffer,
  PULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Enumerate_EnumeratorsA(index, buffer, length, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_Custom_PropertyW(
  DEVINST devinst,
  PCWSTR name,
  PULONG type,
  PVOID buffer,
  PULONG length,
  ULONG flags
) {
  if (!name || !length) {
    return CR_INVALID_POINTER;
  }

  if (flags & ~1u) {
    return CR_INVALID_FLAG;
  }

  PCWSTR id = id_of(devinst);
  if (!id) {
    return CR_INVALID_DEVNODE;
  }

  HKEY dev_key = open_enum(id, KEY_READ);
  if (!dev_key) {
    return CR_NO_SUCH_DEVNODE;
  }

  HKEY params = nullptr;
  LSTATUS st = RegOpenKeyExW(
    dev_key, L"Device Parameters", 0, KEY_QUERY_VALUE, &params
  );
  RegCloseKey(dev_key);
  if (st != ERROR_SUCCESS) {
    return CR_NO_SUCH_VALUE;
  }

  DWORD kind = 0;
  DWORD size = buffer ? *length : 0;
  st = RegQueryValueExW(params, name, nullptr, &kind, buffer, &size);
  RegCloseKey(params);

  if (st == ERROR_FILE_NOT_FOUND) {
    return CR_NO_SUCH_VALUE;
  }

  if (type) {
    *type = kind;
  }

  *length = size;
  if (st == ERROR_MORE_DATA || (!buffer && st == ERROR_SUCCESS)) {
    return CR_BUFFER_SMALL;
  }

  return st == ERROR_SUCCESS ? CR_SUCCESS : from_registry(st);
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_Custom_PropertyA(
  DEVINST devinst,
  PCSTR name,
  PULONG type,
  PVOID buffer,
  PULONG length,
  ULONG flags
) {
  if (!name || !length) {
    return CR_INVALID_POINTER;
  }

  WCHAR name_scratch[260];
  PWSTR name_w = nullptr;
  if (!ansi_to_wide_scratch(
        name, name_scratch, RTL_NUMBER_OF(name_scratch), &name_w
      )) {
    return CR_OUT_OF_MEMORY;
  }

  BYTE stack_buf[512];
  BYTE *wide = stack_buf;
  ULONG wbytes = sizeof(stack_buf);
  ULONG kind = 0;

  CONFIGRET cr = CM_Get_DevNode_Custom_PropertyW(
    devinst, name_w, &kind, wide, &wbytes, flags
  );
  if (cr == CR_BUFFER_SMALL) {
    wide = HeapAlloc(GetProcessHeap(), 0, wbytes);
    if (!wide) {
      free_scratch(name_w, name_scratch);
      return CR_OUT_OF_MEMORY;
    }

    cr = CM_Get_DevNode_Custom_PropertyW(
      devinst, name_w, &kind, wide, &wbytes, flags
    );
  }

  free_scratch(name_w, name_scratch);
  if (cr) {
    if (wide != stack_buf) {
      HeapFree(GetProcessHeap(), 0, wide);
    }

    return cr;
  }

  if (type) {
    *type = kind;
  }

  cr = convert_reg_prop_w_to_a(kind, wide, wbytes, buffer, length);
  if (wide != stack_buf) {
    HeapFree(GetProcessHeap(), 0, wide);
  }

  return cr;
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_Custom_Property_ExW(
  DEVINST devinst,
  PCWSTR name,
  PULONG type,
  PVOID buffer,
  PULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_DevNode_Custom_PropertyW(
    devinst, name, type, buffer, length, flags
  );
}

CMAPI CONFIGRET WINAPI CM_Get_DevNode_Custom_Property_ExA(
  DEVINST devinst,
  PCSTR name,
  PULONG type,
  PVOID buffer,
  PULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_DevNode_Custom_PropertyA(
    devinst, name, type, buffer, length, flags
  );
}

CMAPI CONFIGRET WINAPI CM_Get_Hardware_Profile_InfoW(
  ULONG index,
  PHWPROFILEINFO_W info,
  ULONG flags
) {
  if (!info) {
    return CR_INVALID_POINTER;
  }

  if (flags) {
    return CR_INVALID_FLAG;
  }

  if (index > 0) {
    return CR_NO_MORE_HW_PROFILES;
  }

  info->HWPI_ulHWProfile = 1;
  info->HWPI_dwFlags = 0;
  lstrcpynW(info->HWPI_szFriendlyName, L"Profile 1", MAX_PROFILE_LEN);

  WCHAR name[MAX_PROFILE_LEN];
  DWORD bytes = sizeof(name);
  if (RegGetValueW(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\IDConfigDB\\"
        L"Hardware Profiles\\0001",
        L"FriendlyName", RRF_RT_REG_SZ, nullptr, name, &bytes
      ) == ERROR_SUCCESS && name[0]) {
    lstrcpynW(info->HWPI_szFriendlyName, name, MAX_PROFILE_LEN);
  }

  return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Get_Hardware_Profile_InfoA(
  ULONG index,
  PHWPROFILEINFO_A info,
  ULONG flags
) {
  if (!info) {
    return CR_INVALID_POINTER;
  }

  HWPROFILEINFO_W wide = {0};
  CONFIGRET cr = CM_Get_Hardware_Profile_InfoW(index, &wide, flags);
  if (cr) {
    return cr;
  }

  info->HWPI_ulHWProfile = wide.HWPI_ulHWProfile;
  info->HWPI_dwFlags = wide.HWPI_dwFlags;
  WideCharToMultiByte(
    CP_ACP, 0, wide.HWPI_szFriendlyName, -1,
    info->HWPI_szFriendlyName, MAX_PROFILE_LEN, nullptr, nullptr
  );
  return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Get_Hardware_Profile_Info_ExW(
  ULONG index,
  PHWPROFILEINFO_W info,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Hardware_Profile_InfoW(index, info, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Hardware_Profile_Info_ExA(
  ULONG index,
  PHWPROFILEINFO_A info,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Hardware_Profile_InfoA(index, info, flags);
}

CMAPI CONFIGRET WINAPI CM_Get_Global_State(PULONG state, ULONG flags)
{
  if (!state) {
    return CR_INVALID_POINTER;
  }

  if (flags) {
    return CR_INVALID_FLAG;
  }

  *state = CM_GLOBAL_STATE_CAN_DO_UI |
           CM_GLOBAL_STATE_ON_BIG_STACK |
           CM_GLOBAL_STATE_SERVICES_AVAILABLE;
  return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Get_Global_State_Ex(
  PULONG state,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Get_Global_State(state, flags);
}

CMAPI CONFIGRET WINAPI CM_Is_Dock_Station_Present(PBOOL present_out)
{
  if (!present_out) {
    return CR_INVALID_POINTER;
  }

  DWORD dock_state = 0;
  DWORD bytes = sizeof(dock_state);
  if (RegGetValueW(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\IDConfigDB\\CurrentDockInfo",
        L"DockingState", RRF_RT_REG_DWORD, nullptr, &dock_state, &bytes
      ) == ERROR_SUCCESS && dock_state == 2) {
    *present_out = TRUE;
  }
  else {
    *present_out = FALSE;
  }

  return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Is_Dock_Station_Present_Ex(
  PBOOL present_out,
  void *machine
) {
  LOCAL(machine);
  return CM_Is_Dock_Station_Present(present_out);
}

CMAPI CONFIGRET WINAPI CM_Request_Device_EjectW(
  DEVINST devinst,
  PULONG veto_type,
  PWSTR veto_name,
  ULONG length,
  ULONG flags
) {
  if (flags) {
    return CR_INVALID_FLAG;
  }

  return CM_Query_And_Remove_SubTreeW(
    devinst, veto_type, veto_name, length, 0
  );
}

CMAPI CONFIGRET WINAPI CM_Request_Device_EjectA(
  DEVINST devinst,
  PULONG veto_type,
  PSTR veto_name,
  ULONG length,
  ULONG flags
) {
  if (flags) {
    return CR_INVALID_FLAG;
  }

  return CM_Query_And_Remove_SubTreeA(
    devinst, veto_type, veto_name, length, 0
  );
}

CMAPI CONFIGRET WINAPI CM_Request_Device_Eject_ExW(
  DEVINST devinst,
  PULONG veto_type,
  PWSTR veto_name,
  ULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Request_Device_EjectW(
    devinst, veto_type, veto_name, length, flags
  );
}

CMAPI CONFIGRET WINAPI CM_Request_Device_Eject_ExA(
  DEVINST devinst,
  PULONG veto_type,
  PSTR veto_name,
  ULONG length,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Request_Device_EjectA(
    devinst, veto_type, veto_name, length, flags
  );
}

CMAPI CONFIGRET WINAPI CM_Request_Eject_PC(void)
{
  BOOL docked = FALSE;
  CM_Is_Dock_Station_Present(&docked);
  return docked ? CR_SUCCESS : CR_NO_SUCH_DEVNODE;
}

CMAPI CONFIGRET WINAPI CM_Request_Eject_PC_Ex(void *machine)
{
  LOCAL(machine);
  return CM_Request_Eject_PC();
}

CMAPI CONFIGRET WINAPI CM_Reenumerate_DevNode(DEVINST devinst, ULONG flags)
{
  if (flags & ~0x00000007u) {
    return CR_INVALID_FLAG;
  }

  PCWSTR id = id_of(devinst);
  if (!id) {
    return CR_INVALID_DEVNODE;
  }

  if (!is_root(id) && !present(id)) {
    return CR_NO_SUCH_DEVNODE;
  }

  MIME_PNP_REQUEST *r = nullptr;
  if (NT_SUCCESS(request(MIME_PNP_LIST_DEVICES, 0, nullptr, nullptr, &r))) {
    HeapFree(GetProcessHeap(), 0, r);
  }

  return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Reenumerate_DevNode_Ex(
  DEVINST devinst,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Reenumerate_DevNode(devinst, flags);
}

CMAPI CONFIGRET WINAPI CM_Register_Device_Driver(DEVINST devinst, ULONG flags)
{
  if (flags & ~0x00000003u) {
    return CR_INVALID_FLAG;
  }

  return CM_Setup_DevNode(devinst, 0);
}

CMAPI CONFIGRET WINAPI CM_Register_Device_Driver_Ex(
  DEVINST devinst,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Register_Device_Driver(devinst, flags);
}

CMAPI CONFIGRET WINAPI CM_Run_Detection(ULONG flags)
{
  if (flags & ~0x00000007u) {
    return CR_INVALID_FLAG;
  }

  DEVINST root = node_of(ROOT_ID);
  if (root) {
    CM_Reenumerate_DevNode(root, 0);
  }

  return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Run_Detection_Ex(ULONG flags, void *machine)
{
  LOCAL(machine);
  return CM_Run_Detection(flags);
}

CMAPI CONFIGRET WINAPI CM_Set_HW_Prof(ULONG profile, ULONG flags)
{
  if (flags) {
    return CR_INVALID_FLAG;
  }

  return (profile == 0 || profile == 1) ? CR_SUCCESS : CR_NO_SUCH_VALUE;
}

CMAPI CONFIGRET WINAPI CM_Set_HW_Prof_Ex(
  ULONG profile,
  ULONG flags,
  void *machine
) {
  LOCAL(machine);
  return CM_Set_HW_Prof(profile, flags);
}

CMAPI WORD WINAPI CM_Get_Version(void)
{
  return 0x0400;
}

CMAPI WORD WINAPI CM_Get_Version_Ex(void *machine)
{
  return machine_local(machine) ? 0x0400 : 0;
}

CMAPI BOOL WINAPI CM_Is_Version_Available(WORD version)
{
  return version <= 0x0400;
}

CMAPI BOOL WINAPI CM_Is_Version_Available_Ex(WORD version, void *machine)
{
  return machine_local(machine) && CM_Is_Version_Available(version);
}

/* Genuine Windows 10/11 cfgmgr32 returns CR_CALL_NOT_IMPLEMENTED for these. */
CMAPI CONFIGRET WINAPI CM_Apply_PowerScheme(void)
{
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Delete_PowerScheme(
  const GUID *scheme,
  void *machine
) {
  (void)scheme;
  (void)machine;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Duplicate_PowerScheme(
  const GUID *src,
  GUID **dst,
  void *machine
) {
  (void)src;
  (void)dst;
  (void)machine;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Import_PowerScheme(
  PCWSTR path,
  GUID **dst,
  void *machine
) {
  (void)path;
  (void)dst;
  (void)machine;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_RestoreAll_DefaultPowerSchemes(void *machine)
{
  (void)machine;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Restore_DefaultPowerScheme(
  const GUID *scheme,
  void *machine
) {
  (void)scheme;
  (void)machine;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Set_ActiveScheme(const GUID *scheme, void *machine)
{
  (void)scheme;
  (void)machine;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Write_UserPowerKey(
  const GUID *scheme,
  const GUID *sub,
  const GUID *setting,
  ULONG access,
  ULONG index,
  UCHAR *buffer,
  DWORD size,
  CONFIGRET *error
) {
  (void)scheme;
  (void)sub;
  (void)setting;
  (void)access;
  (void)index;
  (void)buffer;
  (void)size;
  (void)error;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Move_DevNode(
  DEVINST from,
  DEVINST to,
  ULONG flags
) {
  (void)from;
  (void)to;
  (void)flags;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Move_DevNode_Ex(
  DEVINST from,
  DEVINST to,
  ULONG flags,
  void *machine
) {
  (void)from;
  (void)to;
  (void)flags;
  (void)machine;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Query_Remove_SubTree(DEVINST devinst, ULONG flags)
{
  (void)devinst;
  (void)flags;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Query_Remove_SubTree_Ex(
  DEVINST devinst,
  ULONG flags,
  void *machine
) {
  (void)devinst;
  (void)flags;
  (void)machine;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Remove_SubTree(DEVINST devinst, ULONG flags)
{
  (void)devinst;
  (void)flags;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CM_Remove_SubTree_Ex(
  DEVINST devinst,
  ULONG flags,
  void *machine
) {
  (void)devinst;
  (void)flags;
  (void)machine;
  return CR_CALL_NOT_IMPLEMENTED;
}

CMAPI CONFIGRET WINAPI CMP_Get_Device_ID_List(
  PCWSTR filter,
  PWCHAR buffer,
  ULONG length,
  ULONG flags
) {
  return CM_Get_Device_ID_ListW(filter, buffer, length, flags);
}

CMAPI CONFIGRET WINAPI CMP_Get_Device_ID_List_Size(
  PULONG length,
  PCWSTR filter,
  ULONG flags
) {
  return CM_Get_Device_ID_List_SizeW(length, filter, flags);
}

CMAPI CONFIGRET WINAPI CMP_Init_Detection(ULONG magic)
{
  return magic == 0x07020420u ? CR_CALL_NOT_IMPLEMENTED : CR_INVALID_DATA;
}

CMAPI CONFIGRET WINAPI CMP_Report_LogOn(ULONG magic, DWORD pid)
{
  (void)pid;
  return magic == 0x07020420u ? CR_SUCCESS : CR_INVALID_DATA;
}

CMAPI CONFIGRET WINAPI CMP_WaitServicesAvailable(void *machine)
{
  return machine_local(machine) ? CR_SUCCESS : CR_INVALID_POINTER;
}

CMAPI CONFIGRET WINAPI CMP_RegisterServiceNotification(
  PVOID context,
  PVOID filter,
  ULONG flags,
  ULONG unused
) {
  (void)context;
  (void)filter;
  (void)flags;
  (void)unused;
  return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CMP_GetBlockedDriverInfo(
  PBYTE buffer,
  PULONG length,
  ULONG flags,
  void *machine
) {
  if (!machine_local(machine)) {
    return CR_INVALID_MACHINENAME;
  }

  if (!length) {
    return CR_INVALID_POINTER;
  }

  if (flags) {
    return CR_INVALID_FLAG;
  }

  if (buffer && *length >= sizeof(DWORD)) {
    *(DWORD *)buffer = 0;
  }

  *length = 0;
  return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CMP_GetServerSideDeviceInstallFlags(
  PULONG flags_out,
  ULONG flags,
  void *machine
) {
  if (!machine_local(machine)) {
    return CR_INVALID_MACHINENAME;
  }

  if (!flags_out) {
    return CR_INVALID_POINTER;
  }

  if (flags) {
    return CR_INVALID_FLAG;
  }

  DWORD val = 0;
  DWORD bytes = sizeof(val);
  RegGetValueW(
    HKEY_LOCAL_MACHINE,
    L"SOFTWARE\\Policies\\Microsoft\\Windows\\DeviceInstall\\Settings",
    L"DisableSendGenericDriverNotFoundToWER",
    RRF_RT_REG_DWORD, nullptr, &val, &bytes
  );
  *flags_out = val;
  return CR_SUCCESS;
}

static CONFIGRET copy_inf_to_windir(
  PCWSTR inf_path,
  PWSTR dest_out,
  ULONG dest_chars
) {
  if (!inf_path || !*inf_path) {
    return CR_INVALID_POINTER;
  }

  DWORD attrs = GetFileAttributesW(inf_path);
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    return CR_NO_SUCH_VALUE;
  }

  WCHAR inf_dir[MAX_PATH];
  UINT n = GetWindowsDirectoryW(inf_dir, RTL_NUMBER_OF(inf_dir));
  if (!n || n + 32 >= RTL_NUMBER_OF(inf_dir)) {
    return CR_FAILURE;
  }

  lstrcatW(inf_dir, L"\\INF");
  CreateDirectoryW(inf_dir, nullptr);

  WCHAR dst[MAX_PATH];
  for (ULONG i = 0; i < 10000; i++) {
    _snwprintf(dst, RTL_NUMBER_OF(dst), L"%ls\\oem%u.inf", inf_dir, i);
    if (GetFileAttributesW(dst) == INVALID_FILE_ATTRIBUTES) {
      if (!CopyFileW(inf_path, dst, TRUE)) {
        return CR_FAILURE;
      }

      if (dest_out && dest_chars) {
        ULONG need = (ULONG)lstrlenW(dst) + 1;
        if (dest_chars < need) {
          return CR_BUFFER_SMALL;
        }

        memcpy(dest_out, dst, need * sizeof(WCHAR));
      }

      return CR_SUCCESS;
    }
  }

  return CR_FAILURE;
}

CMAPI CONFIGRET WINAPI CM_Add_Driver_PackageW(
  PCWSTR inf_path,
  PCWSTR target_name,
  PCWSTR dest_path,
  ULONG flags,
  ULONG arch,
  PWSTR published_name,
  PULONG published_len,
  PVOID reserved1,
  PVOID reserved2,
  PVOID reserved3
) {
  (void)target_name;
  (void)dest_path;
  (void)flags;
  (void)arch;
  (void)reserved1;
  (void)reserved2;
  (void)reserved3;

  if (!inf_path || !*inf_path) {
    return CR_INVALID_POINTER;
  }

  WCHAR out[MAX_PATH] = {0};
  CONFIGRET cr = copy_inf_to_windir(inf_path, out, RTL_NUMBER_OF(out));
  if (cr) {
    return cr;
  }

  if (published_len) {
    ULONG need = (ULONG)lstrlenW(out) + 1;
    ULONG room = *published_len;
    *published_len = need;
    if (published_name) {
      if (room < need) {
        return CR_BUFFER_SMALL;
      }

      memcpy(published_name, out, need * sizeof(WCHAR));
    }
  }

  return CR_SUCCESS;
}

CMAPI CONFIGRET WINAPI CM_Add_Driver_Package_ExW(
  PCWSTR inf_path,
  PCWSTR target_name,
  PCWSTR dest_path,
  ULONG flags,
  ULONG arch,
  PWSTR published_name,
  PULONG published_len,
  PVOID reserved1,
  PVOID reserved2,
  PVOID reserved3,
  void *machine
) {
  LOCAL(machine);
  return CM_Add_Driver_PackageW(
    inf_path, target_name, dest_path, flags, arch,
    published_name, published_len, reserved1, reserved2, reserved3
  );
}

CMAPI CONFIGRET WINAPI CM_Delete_Driver_PackageW(
  PCWSTR inf_path,
  ULONG flags,
  ULONG arch,
  PVOID reserved1,
  PVOID reserved2,
  PVOID reserved3
) {
  (void)flags;
  (void)arch;
  (void)reserved1;
  (void)reserved2;
  (void)reserved3;

  if (!inf_path || !*inf_path) {
    return CR_INVALID_POINTER;
  }

  if (DeleteFileW(inf_path)) {
    return CR_SUCCESS;
  }

  WCHAR path[MAX_PATH];
  UINT n = GetWindowsDirectoryW(path, RTL_NUMBER_OF(path));
  if (n && n + 6 + lstrlenW(inf_path) < RTL_NUMBER_OF(path)) {
    lstrcatW(path, L"\\INF\\");
    lstrcatW(path, inf_path);
    if (DeleteFileW(path)) {
      return CR_SUCCESS;
    }
  }

  return CR_NO_SUCH_VALUE;
}

CMAPI CONFIGRET WINAPI CM_Delete_Driver_Package_ExW(
  PCWSTR inf_path,
  ULONG flags,
  ULONG arch,
  PVOID reserved1,
  PVOID reserved2,
  PVOID reserved3,
  void *machine
) {
  LOCAL(machine);
  return CM_Delete_Driver_PackageW(
    inf_path, flags, arch, reserved1, reserved2, reserved3
  );
}

CMAPI CONFIGRET WINAPI CM_Install_DevNodeW(
  DEVINST devinst,
  PCWSTR inf_path,
  ULONG flags,
  PVOID reserved1,
  PVOID reserved2,
  PVOID reserved3,
  PVOID reserved4,
  PBOOL reboot_required
) {
  (void)reserved1;
  (void)reserved2;
  (void)reserved3;
  (void)reserved4;

  PCWSTR id = id_of(devinst);
  if (!id) {
    return CR_INVALID_DEVNODE;
  }

  if (reboot_required) {
    *reboot_required = FALSE;
  }

  if (inf_path && *inf_path) {
    copy_inf_to_windir(inf_path, nullptr, 0);
  }

  return CM_Setup_DevNode(devinst, flags & 1u);
}

CMAPI CONFIGRET WINAPI CM_Install_DevNode_ExW(
  DEVINST devinst,
  PCWSTR inf_path,
  ULONG flags,
  PVOID reserved1,
  PVOID reserved2,
  PVOID reserved3,
  PVOID reserved4,
  PBOOL reboot_required,
  void *machine
) {
  LOCAL(machine);
  return CM_Install_DevNodeW(
    devinst, inf_path, flags, reserved1, reserved2, reserved3, reserved4,
    reboot_required
  );
}

CMAPI CONFIGRET WINAPI CM_Install_DriverW(
  PCWSTR inf_path,
  ULONG flags,
  PVOID reserved1,
  PVOID reserved2,
  PVOID reserved3,
  PVOID reserved4,
  PBOOL reboot_required
) {
  (void)flags;
  (void)reserved1;
  (void)reserved2;
  (void)reserved3;
  (void)reserved4;

  if (!inf_path || !*inf_path) {
    return CR_INVALID_POINTER;
  }

  if (reboot_required) {
    *reboot_required = FALSE;
  }

  return copy_inf_to_windir(inf_path, nullptr, 0);
}

CMAPI CONFIGRET WINAPI CM_Uninstall_DriverW(
  PCWSTR inf_path,
  ULONG flags,
  PVOID reserved1,
  PVOID reserved2,
  PVOID reserved3,
  PVOID reserved4,
  PBOOL reboot_required
) {
  (void)reserved1;
  (void)reserved2;
  (void)reserved3;
  (void)reserved4;

  if (reboot_required) {
    *reboot_required = FALSE;
  }

  return CM_Delete_Driver_PackageW(
    inf_path, flags, 0, nullptr, nullptr, nullptr
  );
}

CMAPI CONFIGRET WINAPI CM_Export_Pnp_StateW(
  PCWSTR dest_path,
  ULONG flags,
  PVOID reserved1,
  PVOID reserved2,
  PVOID reserved3,
  PVOID reserved4,
  void *machine
) {
  (void)reserved1;
  (void)reserved2;
  (void)reserved3;
  (void)reserved4;
  LOCAL(machine);

  if (!dest_path || !*dest_path) {
    return CR_INVALID_POINTER;
  }

  if (flags) {
    return CR_INVALID_FLAG;
  }

  HANDLE f = CreateFileW(
    dest_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
    FILE_ATTRIBUTE_NORMAL, nullptr
  );
  if (f == INVALID_HANDLE_VALUE) {
    return CR_FAILURE;
  }

  ULONG chars = 0;
  if (CM_Get_Device_ID_List_SizeW(&chars, nullptr, 0) == CR_SUCCESS && chars) {
    PWSTR list = HeapAlloc(GetProcessHeap(), 0, chars * sizeof(WCHAR));
    if (list) {
      if (CM_Get_Device_ID_ListW(nullptr, list, chars, 0) == CR_SUCCESS) {
        DWORD written = 0;
        WriteFile(f, list, chars * sizeof(WCHAR), &written, nullptr);
      }

      HeapFree(GetProcessHeap(), 0, list);
    }
  }

  CloseHandle(f);
  return CR_SUCCESS;
}
