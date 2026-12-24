/*
 * setupapi: device information sets over cfgmgr32. a set holds devices and a class's interfaces as the kernel's
 * device tree lists them, with properties from their Enum keys. the CM_ functions forward to cfgmgr32, as on windows.
 */
#define MIME_BUILD_SETUPAPI
#include <mime/nt.h>
#include <mime/ntapi.h>
#include <mime/pnp.h>
#include <mime/win32/setupapi.h>

#define LINE_LEN 256

#define DI_DIDCOMPAT 0x00000020u

#define DI_DIDCLASS 0x00000010u

#define DI_ENUMSINGLEINF 0x00010000u

#define ERROR_NO_DRIVER_SELECTED 0xE0000203u

#define SP_MAX_MACHINENAME_LENGTH (MAX_PATH + 3)

#define ERROR_NO_DEVICE_SELECTED ((DWORD)0xE0000203)

#define ERROR_DEVINFO_NOT_REGISTERED ((DWORD)0xE0000209)

#define ERROR_NO_ASSOCIATED_CLASS ((DWORD)0xE0000200)

#define ERROR_NO_COMPAT_DRIVERS ((DWORD)0xE0000228)

#define ERROR_BAD_INTERFACE_INSTALLSECT ((DWORD)0xE000022A)


#define SET_MAGIC 0x53455444 /* 'DTES' */
#define MAX_PATH_CHARS 512

/* windows packs SP_DEVICE_INTERFACE_DETAIL_DATA to a byte on x86. */
#ifdef _WIN64
#define DETAIL_SIZE_W 8
#define DETAIL_SIZE_A 8
#else
#define DETAIL_SIZE_W 6
#define DETAIL_SIZE_A 5
#endif

typedef struct IFACE {
    WCHAR Path[MAX_PATH_CHARS];
    GUID Class;
    DWORD Device; /* index in the set. */
} IFACE;


typedef struct _SP_DEVINSTALL_PARAMS_W {
  DWORD cbSize;
  DWORD Flags;
  DWORD FlagsEx;
  HWND hwndParent;
  PSP_FILE_CALLBACK_W InstallMsgHandler;
  PVOID InstallMsgHandlerContext;
  HSPFILEQ FileQueue;
  ULONG_PTR ClassInstallReserved;
  DWORD Reserved;
  WCHAR DriverPath[MAX_PATH];
}

SP_DEVINSTALL_PARAMS_W, *PSP_DEVINSTALL_PARAMS_W;

#pragma pack(push, 1)
typedef struct _SP_DRVINFO_DATA_V1_W {
  DWORD cbSize;
  DWORD DriverType;
  ULONG_PTR Reserved;
  WCHAR Description[LINE_LEN];
  WCHAR MfgName[LINE_LEN];
  WCHAR ProviderName[LINE_LEN];
}

SP_DRVINFO_DATA_V1_W;

typedef struct _SP_DRVINFO_DATA_V2_W {
  DWORD cbSize;
  DWORD DriverType;
  ULONG_PTR Reserved;
  WCHAR Description[LINE_LEN];
  WCHAR MfgName[LINE_LEN];
  WCHAR ProviderName[LINE_LEN];
  FILETIME DriverDate;
  DWORDLONG DriverVersion;
}

SP_DRVINFO_DATA_V2_W, *PSP_DRVINFO_DATA_V2_W;
#pragma pack(pop)

typedef struct _SP_DRVINFO_DETAIL_DATA_W {
  DWORD cbSize;
  FILETIME InfDate;
  DWORD CompatIDsOffset;
  DWORD CompatIDsLength;
  ULONG_PTR Reserved;
  WCHAR SectionName[LINE_LEN];
  WCHAR InfFileName[MAX_PATH];
  WCHAR DrvDescription[LINE_LEN];
  WCHAR HardwareID[1];
}

SP_DRVINFO_DETAIL_DATA_W, *PSP_DRVINFO_DETAIL_DATA_W;

typedef struct DRIVER_ENTRY {
  DWORD DriverType;
  WCHAR Description[LINE_LEN];
  WCHAR MfgName[LINE_LEN];
  WCHAR ProviderName[LINE_LEN];
  WCHAR SectionName[LINE_LEN];
  WCHAR InfFileName[MAX_PATH];
  WCHAR HardwareID[LINE_LEN];
  FILETIME DriverDate;
  DWORDLONG DriverVersion;
}

DRIVER_ENTRY;

typedef struct DRIVER_LIST {
  DRIVER_ENTRY *Items;
  DWORD Count;
  DWORD Capacity;
  LONG Selected;
}

DRIVER_LIST;

typedef struct _SP_DEVINFO_LIST_DETAIL_DATA_W_EX {
  DWORD cbSize;
  GUID ClassGuid;
  HANDLE RemoteMachineHandle;
  WCHAR RemoteMachineName[SP_MAX_MACHINENAME_LENGTH];
}

SP_DEVINFO_LIST_DETAIL_DATA_W_EX;

typedef struct _SP_DEVINFO_LIST_DETAIL_DATA_A_EX {
  DWORD cbSize;
  GUID ClassGuid;
  HANDLE RemoteMachineHandle;
  CHAR RemoteMachineName[SP_MAX_MACHINENAME_LENGTH];
}

SP_DEVINFO_LIST_DETAIL_DATA_A_EX;

typedef struct _SP_DEVINSTALL_PARAMS_A_EX {
  DWORD cbSize;
  DWORD Flags;
  DWORD FlagsEx;
  HWND hwndParent;
  PSP_FILE_CALLBACK_A InstallMsgHandler;
  PVOID InstallMsgHandlerContext;
  HSPFILEQ FileQueue;
  ULONG_PTR ClassInstallReserved;
  DWORD Reserved;
  CHAR DriverPath[MAX_PATH];
}

SP_DEVINSTALL_PARAMS_A_EX;

#pragma pack(push, 1)
typedef struct _SP_DRVINFO_DATA_V1_A_EX {
  DWORD cbSize;
  DWORD DriverType;
  ULONG_PTR Reserved;
  CHAR Description[LINE_LEN];
  CHAR MfgName[LINE_LEN];
  CHAR ProviderName[LINE_LEN];
}

SP_DRVINFO_DATA_V1_A_EX;

typedef struct _SP_DRVINFO_DATA_V2_A_EX {
  DWORD cbSize;
  DWORD DriverType;
  ULONG_PTR Reserved;
  CHAR Description[LINE_LEN];
  CHAR MfgName[LINE_LEN];
  CHAR ProviderName[LINE_LEN];
  FILETIME DriverDate;
  DWORDLONG DriverVersion;
}

SP_DRVINFO_DATA_V2_A_EX;
#pragma pack(pop)

typedef struct _SP_DRVINFO_DETAIL_DATA_A_EX {
  DWORD cbSize;
  FILETIME InfDate;
  DWORD CompatIDsOffset;
  DWORD CompatIDsLength;
  ULONG_PTR Reserved;
  CHAR SectionName[LINE_LEN];
  CHAR InfFileName[MAX_PATH];
  CHAR DrvDescription[LINE_LEN];
  CHAR HardwareID[1];
}

SP_DRVINFO_DETAIL_DATA_A_EX;

typedef struct _SP_DRVINSTALL_PARAMS_EX {
  DWORD cbSize;
  DWORD Rank;
  DWORD Flags;
  DWORD_PTR PrivateData;
  DWORD Reserved;
}

SP_DRVINSTALL_PARAMS_EX;

typedef struct DEVICE {
    WCHAR Id[MAX_DEVICE_ID_LEN];
    DEVINST Inst;
    GUID Class;
    PVOID ClassParams; /* what SetupDiSetClassInstallParams left, as given. */
    DWORD ClassParamsSize;
    SP_DEVINSTALL_PARAMS_W InstallParams;
    BOOL HasInstallParams;
    DRIVER_LIST ClassDrivers;
    DRIVER_LIST CompatDrivers;
} DEVICE;

typedef struct DEVICE_SET {
    DWORD Magic;
    GUID Class;
    BOOL HasClass;
    DEVICE *Devices;
    DWORD DeviceCount, DeviceCapacity;
    IFACE *Ifaces;
    DWORD IfaceCount, IfaceCapacity;
    PVOID ClassParams;
    DWORD ClassParamsSize;
    SP_DEVINSTALL_PARAMS_W InstallParams;
    BOOL HasInstallParams;
    DRIVER_LIST ClassDrivers;
    DWORD SelectedDevice;
} DEVICE_SET;


static void clear_driver_list(DRIVER_LIST *list);

static DRIVER_LIST *driver_list_of( DEVICE_SET *s, DEVICE *d, DWORD type );

static void parse_driver_ver( PCWSTR date_str, PCWSTR ver_str, FILETIME *ft, DWORDLONG *ver );

static void load_single_inf_drivers( DRIVER_LIST *list, DWORD type, PCWSTR inf_path );

static void fill_drvinfo_w( const DRIVER_ENTRY *e, DWORD index, PSP_DRVINFO_DATA_V2_W out );

WINSETUPAPI BOOL WINAPI SetupDiDestroyDriverInfoList( HDEVINFO set, PSP_DEVINFO_DATA device, DWORD type );

WINSETUPAPI BOOL WINAPI SetupDiGetDriverInfoDetailW( HDEVINFO set, PSP_DEVINFO_DATA device, PVOID driver, PVOID detail, DWORD detail_size, PDWORD required );

WINSETUPAPI BOOL WINAPI SetupDiGetSelectedDriverW( HDEVINFO set, PSP_DEVINFO_DATA device, PVOID driver );

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInstallParamsW( HDEVINFO set, PSP_DEVINFO_DATA device, PVOID params );

WINSETUPAPI BOOL WINAPI SetupDiSetDeviceInstallParamsW( HDEVINFO set, PSP_DEVINFO_DATA device, PVOID params );

WINSETUPAPI BOOL WINAPI SetupDiSetSelectedDevice( HDEVINFO set, PSP_DEVINFO_DATA device );

static BOOL class_params(HDEVINFO set, PSP_DEVINFO_DATA device, PVOID **params, DWORD **size);

static BOOL bad_header(PSP_CLASSINSTALL_HEADER header, DWORD size);

static BOOL di_copy_wide( PCWSTR text, PWSTR buf, DWORD size, PDWORD required );

static BOOL di_copy_ansi( PCWSTR text, PSTR buf, DWORD size, PDWORD required );

WINSETUPAPI BOOL WINAPI SetupDiGetClassDescriptionExW( const GUID *guid, PWSTR desc, DWORD size, PDWORD required, PCWSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiGetClassDescriptionW( const GUID *guid, PWSTR desc, DWORD size, PDWORD required );

WINSETUPAPI BOOL WINAPI SetupDiGetClassDescriptionExA( const GUID *guid, PSTR desc, DWORD size, PDWORD required, PCSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiBuildClassInfoListExW( DWORD flags, GUID *list, DWORD list_size, PDWORD required, PCWSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiBuildClassInfoList( DWORD flags, GUID *list, DWORD list_size, PDWORD required );

WINSETUPAPI BOOL WINAPI SetupDiBuildClassInfoListExA( DWORD flags, GUID *list, DWORD list_size, PDWORD required, PCSTR machine, PVOID reserved );

WINSETUPAPI HKEY WINAPI SetupDiOpenClassRegKeyExA( const GUID *guid, REGSAM access, DWORD flags, PCSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiGetINFClassW( PCWSTR inf_name, GUID *class_guid, PWSTR class_name, DWORD class_name_size, PDWORD required_size );

WINSETUPAPI BOOL WINAPI SetupDiGetINFClassA( PCSTR inf_name, GUID *class_guid, PSTR class_name, DWORD class_name_size, PDWORD required_size );

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInfoListClass( HDEVINFO set, GUID *class_guid );

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInfoListDetailW( HDEVINFO set, SP_DEVINFO_LIST_DETAIL_DATA_W_EX *detail );

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInfoListDetailA( HDEVINFO set, SP_DEVINFO_LIST_DETAIL_DATA_A_EX *detail );

WINSETUPAPI BOOL WINAPI SetupDiDeleteDeviceInfo( HDEVINFO set, PSP_DEVINFO_DATA devinfo_data );

WINSETUPAPI BOOL WINAPI SetupDiRegisterDeviceInfo( HDEVINFO set, PSP_DEVINFO_DATA devinfo_data, DWORD flags, PVOID compare_proc, PVOID compare_context, PSP_DEVINFO_DATA dup_device );

WINSETUPAPI HKEY WINAPI SetupDiCreateDevRegKeyA( HDEVINFO set, PSP_DEVINFO_DATA device, DWORD scope, DWORD profile, DWORD key_type, HINF inf, PCSTR inf_section );

WINSETUPAPI BOOL WINAPI SetupDiDeleteDevRegKey( HDEVINFO set, PSP_DEVINFO_DATA device, DWORD scope, DWORD profile, DWORD key_type );

WINSETUPAPI BOOL WINAPI SetupDiCreateDeviceInterfaceW( HDEVINFO set, PSP_DEVINFO_DATA device, const GUID *iface_class, PCWSTR ref_str, DWORD flags, PSP_DEVICE_INTERFACE_DATA iface_data );

WINSETUPAPI BOOL WINAPI SetupDiCreateDeviceInterfaceA( HDEVINFO set, PSP_DEVINFO_DATA device, const GUID *iface_class, PCSTR ref_str, DWORD flags, PSP_DEVICE_INTERFACE_DATA iface_data );

WINSETUPAPI HKEY WINAPI SetupDiCreateDeviceInterfaceRegKeyA( HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface, DWORD reserved, REGSAM access, HINF inf, PCSTR inf_section );

WINSETUPAPI BOOL WINAPI SetupDiDeleteDeviceInterfaceRegKey( HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface, DWORD reserved );

WINSETUPAPI BOOL WINAPI SetupDiDeleteDeviceInterfaceData( HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface );

WINSETUPAPI BOOL WINAPI SetupDiRemoveDeviceInterface( HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface );

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInterfaceAlias( HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface, const GUID *alias_class, PSP_DEVICE_INTERFACE_DATA alias_data );

WINSETUPAPI BOOL WINAPI SetupDiSetDeviceInterfaceDefault( HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface, DWORD flags, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiSetDevicePropertyW( HDEVINFO set, PSP_DEVINFO_DATA device, const DEVPROPKEY *key, DEVPROPTYPE type, const BYTE *buffer, DWORD size, DWORD flags );

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInterfacePropertyKeys( HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface, DEVPROPKEY *keys, DWORD max_count, PDWORD required_count, DWORD flags );

WINSETUPAPI BOOL WINAPI SetupDiSetDeviceInterfacePropertyW( HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface, const DEVPROPKEY *key, DEVPROPTYPE type, const BYTE *buffer, DWORD size, DWORD flags );

WINSETUPAPI BOOL WINAPI SetupDiGetClassPropertyExW( const GUID *guid, const DEVPROPKEY *key, DEVPROPTYPE *type, PBYTE buffer, DWORD size, PDWORD required, DWORD flags, PCWSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiGetClassPropertyW( const GUID *guid, const DEVPROPKEY *key, DEVPROPTYPE *type, PBYTE buffer, DWORD size, PDWORD required, DWORD flags );

WINSETUPAPI BOOL WINAPI SetupDiSetClassPropertyExW( const GUID *guid, const DEVPROPKEY *key, DEVPROPTYPE type, const BYTE *buffer, DWORD size, DWORD flags, PCWSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiSetClassPropertyW( const GUID *guid, const DEVPROPKEY *key, DEVPROPTYPE type, const BYTE *buffer, DWORD size, DWORD flags );

WINSETUPAPI BOOL WINAPI SetupDiGetClassPropertyKeysExW( const GUID *guid, DEVPROPKEY *keys, DWORD max_count, PDWORD required_count, DWORD flags, PCWSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiGetClassPropertyKeys( const GUID *guid, DEVPROPKEY *keys, DWORD max_count, PDWORD required_count, DWORD flags );

WINSETUPAPI BOOL WINAPI SetupDiGetClassRegistryPropertyW( const GUID *guid, DWORD property, PDWORD reg_type, PBYTE buffer, DWORD size, PDWORD required, PCWSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiGetClassRegistryPropertyA( const GUID *guid, DWORD property, PDWORD reg_type, PBYTE buffer, DWORD size, PDWORD required, PCSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiSetClassRegistryPropertyW( const GUID *guid, DWORD property, const BYTE *buffer, DWORD size, PCWSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiSetClassRegistryPropertyA( const GUID *guid, DWORD property, const BYTE *buffer, DWORD size, PCSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiGetCustomDevicePropertyW( HDEVINFO set, PSP_DEVINFO_DATA device, PCWSTR custom_prop, DWORD flags, PDWORD reg_type, PBYTE buffer, DWORD size, PDWORD required );

WINSETUPAPI BOOL WINAPI SetupDiGetCustomDevicePropertyA( HDEVINFO set, PSP_DEVINFO_DATA device, PCSTR custom_prop, DWORD flags, PDWORD reg_type, PBYTE buffer, DWORD size, PDWORD required );

WINSETUPAPI BOOL WINAPI SetupDiGetSelectedDevice( HDEVINFO set, PSP_DEVINFO_DATA devinfo_data );

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInstallParamsA( HDEVINFO set, PSP_DEVINFO_DATA device, SP_DEVINSTALL_PARAMS_A_EX *params );

WINSETUPAPI BOOL WINAPI SetupDiSetDeviceInstallParamsA( HDEVINFO set, PSP_DEVINFO_DATA device, SP_DEVINSTALL_PARAMS_A_EX *params );

WINSETUPAPI BOOL WINAPI SetupDiGetSelectedDriverA( HDEVINFO set, PSP_DEVINFO_DATA device, SP_DRVINFO_DATA_V2_A_EX *driver );

WINSETUPAPI BOOL WINAPI SetupDiSetSelectedDriverW( HDEVINFO set, PSP_DEVINFO_DATA device, PSP_DRVINFO_DATA_V2_W driver );

WINSETUPAPI BOOL WINAPI SetupDiSetSelectedDriverA( HDEVINFO set, PSP_DEVINFO_DATA device, SP_DRVINFO_DATA_V2_A_EX *driver );

WINSETUPAPI BOOL WINAPI SetupDiGetDriverInfoDetailA( HDEVINFO set, PSP_DEVINFO_DATA device, SP_DRVINFO_DATA_V2_A_EX *driver, SP_DRVINFO_DETAIL_DATA_A_EX *detail, DWORD detail_size, PDWORD required_size );

WINSETUPAPI BOOL WINAPI SetupDiSetDriverInstallParamsW( HDEVINFO set, PSP_DEVINFO_DATA device, PSP_DRVINFO_DATA_V2_W driver, SP_DRVINSTALL_PARAMS_EX *params );

WINSETUPAPI BOOL WINAPI SetupDiSetDriverInstallParamsA( HDEVINFO set, PSP_DEVINFO_DATA device, SP_DRVINFO_DATA_V2_A_EX *driver, SP_DRVINSTALL_PARAMS_EX *params );

WINSETUPAPI BOOL WINAPI SetupDiCancelDriverInfoSearch(HDEVINFO set);

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileListExW( PDWORD list, DWORD list_size, PDWORD required, PDWORD current_index, PCWSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileList( PDWORD list, DWORD list_size, PDWORD required, PDWORD current_index );

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileListExA( PDWORD list, DWORD list_size, PDWORD required, PDWORD current_index, PCSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileFriendlyNameExW( DWORD profile, PWSTR name, DWORD size, PDWORD required, PCWSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileFriendlyNameW( DWORD profile, PWSTR name, DWORD size, PDWORD required );

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileFriendlyNameExA( DWORD profile, PSTR name, DWORD size, PDWORD required, PCSTR machine, PVOID reserved );

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileFriendlyNameA( DWORD profile, PSTR name, DWORD size, PDWORD required );

WINSETUPAPI BOOL WINAPI SetupDiInstallClassExW( HWND owner, PCWSTR inf_path, DWORD flags, HSPFILEQ queue, const GUID *iface_class, PVOID reserved1, PVOID reserved2 );

WINSETUPAPI BOOL WINAPI SetupDiInstallClassW( HWND owner, PCWSTR inf_path, DWORD flags, HSPFILEQ queue );

WINSETUPAPI BOOL WINAPI SetupDiInstallClassExA( HWND owner, PCSTR inf_path, DWORD flags, HSPFILEQ queue, const GUID *iface_class, PVOID reserved1, PVOID reserved2 );

WINSETUPAPI BOOL WINAPI SetupDiInstallClassA( HWND owner, PCSTR inf_path, DWORD flags, HSPFILEQ queue );

WINSETUPAPI BOOL WINAPI SetupDiInstallDevice( HDEVINFO set, PSP_DEVINFO_DATA device );

WINSETUPAPI BOOL WINAPI SetupDiInstallDeviceInterfaces( HDEVINFO set, PSP_DEVINFO_DATA device );

WINSETUPAPI BOOL WINAPI SetupDiInstallDriverFiles( HDEVINFO set, PSP_DEVINFO_DATA device );

WINSETUPAPI BOOL WINAPI SetupDiChangeState( HDEVINFO set, PSP_DEVINFO_DATA device );

WINSETUPAPI BOOL WINAPI SetupDiRemoveDevice( HDEVINFO set, PSP_DEVINFO_DATA device );

WINSETUPAPI BOOL WINAPI SetupDiUnremoveDevice( HDEVINFO set, PSP_DEVINFO_DATA device );

WINSETUPAPI BOOL WINAPI SetupDiRestartDevices( HDEVINFO set, PSP_DEVINFO_DATA device );

WINSETUPAPI BOOL WINAPI SetupDiRegisterCoDeviceInstallers( HDEVINFO set, PSP_DEVINFO_DATA device );

WINSETUPAPI BOOL WINAPI SetupDiSelectDevice( HDEVINFO set, PSP_DEVINFO_DATA device );

WINSETUPAPI BOOL WINAPI SetupDiSelectBestCompatDrv( HDEVINFO set, PSP_DEVINFO_DATA device );

WINSETUPAPI BOOL WINAPI SetupDiSelectOEMDrv( HWND owner, HDEVINFO set, PSP_DEVINFO_DATA device );

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved)
{
    return TRUE;
}

static BOOL same_guid(const GUID *a, const GUID *b)
{
    return !memcmp(a, b, sizeof(GUID));
}

static DEVICE_SET *set_of(HDEVINFO h)
{
    DEVICE_SET *s = h;
    if (!s || h == INVALID_HANDLE_VALUE || s->Magic != SET_MAGIC) {
        SetLastError(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    return s;
}

static BOOL grow(void **items, DWORD *capacity, DWORD count, SIZE_T size)
{
    if (count < *capacity)
        return TRUE;
    DWORD next = *capacity ? *capacity * 2 : 8;
    void *grown = *items ? HeapReAlloc(GetProcessHeap(), 0, *items, next * size)
                         : HeapAlloc(GetProcessHeap(), 0, next * size);
    if (!grown)
        return FALSE;
    *items = grown;
    *capacity = next;
    return TRUE;
}

static BOOL parse_guid(PCWSTR text, GUID *out)
{
    static const BYTE DIGITS[] = {8, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2};
    ULONG v[11];
    if (*text++ != L'{')
        return FALSE;
    for (int i = 0; i < 11; i++) {
        v[i] = 0;
        for (int d = 0; d < DIGITS[i]; d++) {
            WCHAR c = *text++;
            int h = c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : c >= L'A' && c <= L'F' ? c - L'A' + 10 : -1;
            if (h < 0)
                return FALSE;
            v[i] = v[i] << 4 | (ULONG)h;
        }
        if ((i < 3 || i == 4) && *text++ != L'-')
            return FALSE;
    }
    *out = (GUID){v[0], (USHORT)v[1], (USHORT)v[2],
                  {(BYTE)v[3], (BYTE)v[4], (BYTE)v[5], (BYTE)v[6], (BYTE)v[7], (BYTE)v[8], (BYTE)v[9], (BYTE)v[10]}};
    return TRUE;
}

static GUID class_of(DEVINST inst)
{
    WCHAR text[64];
    ULONG size = sizeof(text);
    GUID guid = {};
    if (!CM_Get_DevNode_Registry_PropertyW(inst, CM_DRP_CLASSGUID, nullptr, text, &size, 0))
        parse_guid(text, &guid);
    return guid;
}

/* adds the device when new. returns its index or ~0. */
static DWORD add_device(DEVICE_SET *s, PCWSTR id)
{
    for (DWORD i = 0; i < s->DeviceCount; i++)
        if (!lstrcmpiW(s->Devices[i].Id, id))
            return i;
    DEVINST inst;
    if (CM_Locate_DevNodeW(&inst, id, CM_LOCATE_DEVNODE_PHANTOM))
        return ~0u;
    if (!grow((void **)&s->Devices, &s->DeviceCapacity, s->DeviceCount, sizeof(DEVICE)))
        return ~0u;
    DEVICE *d = &s->Devices[s->DeviceCount];
    memset(d, 0, sizeof(*d));
    d->ClassDrivers.Selected = -1;
    d->CompatDrivers.Selected = -1;
    lstrcpynW(d->Id, id, MAX_DEVICE_ID_LEN);
    d->Inst = inst;
    d->Class = class_of(inst);
    return s->DeviceCount++;
}

static BOOL prefix_matches(PCWSTR id, PCWSTR enumerator)
{
    if (!enumerator || !enumerator[0])
        return TRUE;
    int n = lstrlenW(enumerator);
    return CompareStringOrdinal(id, n, enumerator, n, TRUE) == CSTR_EQUAL && id[n] == L'\\';
}

/* asks the kernel for interface paths of one class or of every class, or for the present devices. */
static MIME_PNP_REQUEST *ask(MIME_PNP_CLASS klass, ULONG flags, const GUID *guid)
{
    for (ULONG chars = 4096;;) {
        ULONG size = (ULONG)sizeof(MIME_PNP_REQUEST) + chars * sizeof(WCHAR);
        MIME_PNP_REQUEST *r = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
        if (!r)
            return nullptr;
        r->Flags = flags;
        if (guid)
            r->Class = *guid;
        NTSTATUS status = NtPlugPlayControl(klass, r, size);
        if (NT_SUCCESS(status))
            return r;
        ULONG need = r->OutChars;
        HeapFree(GetProcessHeap(), 0, r);
        if (status != STATUS_BUFFER_TOO_SMALL || need <= chars)
            return nullptr;
        chars = need;
    }
}

static BOOL add_interfaces(DEVICE_SET *s, const GUID *guid, BOOL all, PCWSTR enumerator)
{
    MIME_PNP_REQUEST *r = ask(MIME_PNP_LIST_INTERFACES, all, guid);
    if (!r)
        return FALSE;
    for (PCWSTR p = r->Out; *p; p += lstrlenW(p) + 1) {
        DEVPROPTYPE type;
        WCHAR id[MAX_DEVICE_ID_LEN];
        ULONG size = sizeof(id);
        if (CM_Get_Device_Interface_PropertyW(p, &DEVPKEY_Device_InstanceId, &type, (PBYTE)id, &size, 0))
            continue;
        if (!prefix_matches(id, enumerator))
            continue;
        DWORD device = add_device(s, id);
        if (device == ~0u || !grow((void **)&s->Ifaces, &s->IfaceCapacity, s->IfaceCount, sizeof(IFACE)))
            continue;
        IFACE *i = &s->Ifaces[s->IfaceCount++];
        lstrcpynW(i->Path, p, MAX_PATH_CHARS);
        i->Device = device;
        /* each interface's class, from the kernel. */
        BYTE query[sizeof(MIME_PNP_REQUEST) + MAX_DEVICE_ID_LEN * sizeof(WCHAR)] = {};
        MIME_PNP_REQUEST *q = (MIME_PNP_REQUEST *)query;
        lstrcpynW(q->Instance, p, RTL_NUMBER_OF(q->Instance));
        if (NT_SUCCESS(NtPlugPlayControl(MIME_PNP_INTERFACE_DEVICE, q, sizeof(query))))
            i->Class = q->Class;
        else if (guid)
            i->Class = *guid;
    }
    HeapFree(GetProcessHeap(), 0, r);
    return TRUE;
}

static BOOL add_devices(DEVICE_SET *s, const GUID *guid, PCWSTR enumerator)
{
    MIME_PNP_REQUEST *r = ask(MIME_PNP_LIST_DEVICES, 0, nullptr);
    if (!r)
        return FALSE;
    for (PCWSTR p = r->Out; *p; p += lstrlenW(p) + 1) {
        if (!prefix_matches(p, enumerator))
            continue;
        DEVINST inst;
        if (CM_Locate_DevNodeW(&inst, p, 0))
            continue;
        GUID klass = class_of(inst);
        if (guid && !same_guid(&klass, guid))
            continue;
        add_device(s, p);
    }
    HeapFree(GetProcessHeap(), 0, r);
    return TRUE;
}

static DEVICE_SET *new_set(const GUID *guid)
{
    DEVICE_SET *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
    if (!s) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    s->Magic = SET_MAGIC;
    s->SelectedDevice = ~0u;
    s->ClassDrivers.Selected = -1;
    if (guid) {
        s->Class = *guid;
        s->HasClass = TRUE;
    }
    return s;
}

/* ------------------------------------------------------------------ sets */

WINSETUPAPI HDEVINFO WINAPI SetupDiCreateDeviceInfoList(const GUID *guid, HWND parent)
{
    DEVICE_SET *s = new_set(guid);
    return s ? s : INVALID_HANDLE_VALUE;
}

WINSETUPAPI BOOL WINAPI SetupDiCreateDeviceInfoW(HDEVINFO set, PCWSTR name, const GUID *guid, PCWSTR description,
                                                HWND parent, DWORD flags, PSP_DEVINFO_DATA data)
{
    DEVICE_SET *s = set_of(set);
    if (!s)
        return FALSE;
    if (!name || !*name || !guid || (flags & ~(DICD_GENERATE_ID | DICD_INHERIT_CLASSDRVS)))
        SetLastError(ERROR_INVALID_PARAMETER);
    else if (data && data->cbSize != sizeof(*data))
        SetLastError(ERROR_INVALID_USER_BUFFER);
    else if (s->HasClass && !same_guid(&s->Class, guid))
        SetLastError(ERROR_CLASS_MISMATCH);
    else {
        /* The device tree can enumerate existing devices, but cannot create a new devnode.
         * Return a normal failure rather than inventing a device or touching host hardware. */
        SetLastError(ERROR_NOT_SUPPORTED);
    }
    return FALSE;
}

WINSETUPAPI BOOL WINAPI SetupDiCreateDeviceInfoA(HDEVINFO set, PCSTR name, const GUID *guid, PCSTR description,
                                                HWND parent, DWORD flags, PSP_DEVINFO_DATA data)
{
    WCHAR wide[MAX_DEVICE_ID_LEN];
    if (name && !MultiByteToWideChar(CP_ACP, 0, name, -1, wide, RTL_NUMBER_OF(wide)))
        return FALSE;
    /* The read-only provider never persists a device description. */
    return SetupDiCreateDeviceInfoW(set, name ? wide : nullptr, guid, nullptr, parent, flags, data);
}

WINSETUPAPI HDEVINFO WINAPI SetupDiGetClassDevsExW(const GUID *guid, PCWSTR enumerator, HWND parent, DWORD flags,
                                                   HDEVINFO existing, PCWSTR machine, PVOID reserved)
{
    if (machine && machine[0]) {
        SetLastError(ERROR_INVALID_MACHINENAME);
        return INVALID_HANDLE_VALUE;
    }
    if (!guid && !(flags & DIGCF_ALLCLASSES)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    DEVICE_SET *s = existing ? set_of(existing) : new_set((flags & DIGCF_DEVICEINTERFACE) ? nullptr : guid);
    if (!s)
        return INVALID_HANDLE_VALUE;
    BOOL all = (flags & DIGCF_ALLCLASSES) != 0;
    BOOL ok = (flags & DIGCF_DEVICEINTERFACE) ? add_interfaces(s, guid, all, enumerator)
                                              : add_devices(s, all ? nullptr : guid, enumerator);
    if (!ok && !existing) {
        HeapFree(GetProcessHeap(), 0, s);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
    return s;
}

WINSETUPAPI HDEVINFO WINAPI SetupDiGetClassDevsW(const GUID *guid, PCWSTR enumerator, HWND parent, DWORD flags)
{
    return SetupDiGetClassDevsExW(guid, enumerator, parent, flags, nullptr, nullptr, nullptr);
}

WINSETUPAPI HDEVINFO WINAPI SetupDiGetClassDevsExA(const GUID *guid, PCSTR enumerator, HWND parent, DWORD flags,
                                                   HDEVINFO existing, PCSTR machine, PVOID reserved)
{
    WCHAR w[MAX_DEVICE_ID_LEN];
    WCHAR name[MAX_PATH];
    if (enumerator && !MultiByteToWideChar(CP_ACP, 0, enumerator, -1, w, MAX_DEVICE_ID_LEN)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    if (machine && !MultiByteToWideChar(CP_ACP, 0, machine, -1, name, MAX_PATH)) {
        SetLastError(ERROR_INVALID_MACHINENAME);
        return INVALID_HANDLE_VALUE;
    }
    return SetupDiGetClassDevsExW(guid, enumerator ? w : nullptr, parent, flags, existing, machine ? name : nullptr,
                                  reserved);
}

WINSETUPAPI HDEVINFO WINAPI SetupDiGetClassDevsA(const GUID *guid, PCSTR enumerator, HWND parent, DWORD flags)
{
    return SetupDiGetClassDevsExA(guid, enumerator, parent, flags, nullptr, nullptr, nullptr);
}

WINSETUPAPI BOOL WINAPI SetupDiDestroyDeviceInfoList(HDEVINFO set)
{
    DEVICE_SET *s = set_of(set);
    if (!s)
        return FALSE;
    s->Magic = 0;
    for (DWORD i = 0; i < s->DeviceCount; i++) {
        HeapFree(GetProcessHeap(), 0, s->Devices[i].ClassParams);
        clear_driver_list(&s->Devices[i].ClassDrivers);
        clear_driver_list(&s->Devices[i].CompatDrivers);
    }
    clear_driver_list(&s->ClassDrivers);
    HeapFree(GetProcessHeap(), 0, s->ClassParams);
    HeapFree(GetProcessHeap(), 0, s->Devices);
    HeapFree(GetProcessHeap(), 0, s->Ifaces);
    HeapFree(GetProcessHeap(), 0, s);
    return TRUE;
}

static BOOL fill_devinfo(DEVICE_SET *s, DWORD index, PSP_DEVINFO_DATA data)
{
    data->ClassGuid = s->Devices[index].Class;
    data->DevInst = s->Devices[index].Inst;
    data->Reserved = index + 1;
    return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiEnumDeviceInfo(HDEVINFO set, DWORD index, PSP_DEVINFO_DATA data)
{
    DEVICE_SET *s = set_of(set);
    if (!s)
        return FALSE;
    if (!data || data->cbSize != sizeof(SP_DEVINFO_DATA)) {
        SetLastError(ERROR_INVALID_USER_BUFFER);
        return FALSE;
    }
    if (index >= s->DeviceCount) {
        SetLastError(ERROR_NO_MORE_ITEMS);
        return FALSE;
    }
    return fill_devinfo(s, index, data);
}

static DEVICE *device_of(DEVICE_SET *s, PSP_DEVINFO_DATA data)
{
    if (!data || data->cbSize != sizeof(SP_DEVINFO_DATA)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    if (!data->Reserved || data->Reserved > s->DeviceCount) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    return &s->Devices[data->Reserved - 1];
}

WINSETUPAPI BOOL WINAPI SetupDiOpenDeviceInfoW(HDEVINFO set, PCWSTR instance, HWND parent, DWORD flags,
                                               PSP_DEVINFO_DATA data)
{
    DEVICE_SET *s = set_of(set);
    if (!s)
        return FALSE;
    if (!instance) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (data && data->cbSize != sizeof(SP_DEVINFO_DATA)) {
        SetLastError(ERROR_INVALID_USER_BUFFER);
        return FALSE;
    }
    DWORD index = add_device(s, instance);
    if (index == ~0u) {
        SetLastError(ERROR_NO_SUCH_DEVINST);
        return FALSE;
    }
    return !data || fill_devinfo(s, index, data);
}

WINSETUPAPI BOOL WINAPI SetupDiOpenDeviceInfoA(HDEVINFO set, PCSTR instance, HWND parent, DWORD flags,
                                               PSP_DEVINFO_DATA data)
{
    WCHAR w[MAX_DEVICE_ID_LEN];
    if (instance)
        MultiByteToWideChar(CP_ACP, 0, instance, -1, w, MAX_DEVICE_ID_LEN);
    return SetupDiOpenDeviceInfoW(set, instance ? w : nullptr, parent, flags, data);
}

/* ------------------------------------------------------------------ interfaces */

WINSETUPAPI BOOL WINAPI SetupDiEnumDeviceInterfaces(HDEVINFO set, PSP_DEVINFO_DATA device, const GUID *guid,
                                                    DWORD index, PSP_DEVICE_INTERFACE_DATA data)
{
    DEVICE_SET *s = set_of(set);
    if (!s)
        return FALSE;
    if (!guid || !data || data->cbSize != sizeof(*data)) {
        SetLastError(data && data->cbSize != sizeof(*data) ? ERROR_INVALID_USER_BUFFER : ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    DWORD only = ~0u;
    if (device) {
        DEVICE *d = device_of(s, device);
        if (!d)
            return FALSE;
        only = (DWORD)(d - s->Devices);
    }
    for (DWORD i = 0, n = 0; i < s->IfaceCount; i++) {
        IFACE *f = &s->Ifaces[i];
        if (!same_guid(&f->Class, guid) || (only != ~0u && f->Device != only))
            continue;
        if (n++ != index)
            continue;
        data->InterfaceClassGuid = f->Class;
        data->Flags = SPINT_ACTIVE;
        data->Reserved = i + 1;
        return TRUE;
    }
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
}

static IFACE *iface_of(DEVICE_SET *s, PSP_DEVICE_INTERFACE_DATA data)
{
    if (!data || data->cbSize != sizeof(*data) || !data->Reserved || data->Reserved > s->IfaceCount) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    return &s->Ifaces[data->Reserved - 1];
}

/* the path follows a 4 byte header. with no buffer or a small one, only the size needed. */
static BOOL interface_detail(HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface, void *detail, DWORD size,
                             PDWORD required, PSP_DEVINFO_DATA device, BOOL wide)
{
    DEVICE_SET *s = set_of(set);
    if (!s)
        return FALSE;
    IFACE *f = iface_of(s, iface);
    if (!f)
        return FALSE;
    DWORD header_size = wide ? DETAIL_SIZE_W : DETAIL_SIZE_A;
    if (detail && *(DWORD *)detail != header_size) {
        SetLastError(ERROR_INVALID_USER_BUFFER);
        return FALSE;
    }
    if (!detail && size) {
        SetLastError(ERROR_INVALID_USER_BUFFER);
        return FALSE;
    }
    DWORD chars = (DWORD)lstrlenW(f->Path) + 1;
    DWORD need = sizeof(DWORD) + (wide ? chars * sizeof(WCHAR)
                                       : (DWORD)WideCharToMultiByte(CP_ACP, 0, f->Path, -1, nullptr, 0, nullptr, nullptr));
    if (required)
        *required = need;
    if (device && device->cbSize == sizeof(SP_DEVINFO_DATA))
        fill_devinfo(s, f->Device, device);
    if (!detail || size < need) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    if (wide)
        memcpy((BYTE *)detail + sizeof(DWORD), f->Path, chars * sizeof(WCHAR));
    else
        WideCharToMultiByte(CP_ACP, 0, f->Path, -1, (CHAR *)detail + sizeof(DWORD), (int)(size - sizeof(DWORD)),
                            nullptr, nullptr);
    return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInterfaceDetailW(HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface,
                                                         PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail, DWORD size,
                                                         PDWORD required, PSP_DEVINFO_DATA device)
{
    return interface_detail(set, iface, detail, size, required, device, TRUE);
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInterfaceDetailA(HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface,
                                                         PSP_DEVICE_INTERFACE_DETAIL_DATA_A detail, DWORD size,
                                                         PDWORD required, PSP_DEVINFO_DATA device)
{
    return interface_detail(set, iface, detail, size, required, device, FALSE);
}

/* ------------------------------------------------------------------ properties */

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInstanceIdW(HDEVINFO set, PSP_DEVINFO_DATA device, PWSTR buffer, DWORD size,
                                                    PDWORD required)
{
    DEVICE_SET *s = set_of(set);
    DEVICE *d = s ? device_of(s, device) : nullptr;
    if (!d)
        return FALSE;
    DWORD need = (DWORD)lstrlenW(d->Id) + 1;
    if (required)
        *required = need;
    if (!buffer || size < need) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(buffer, d->Id, need * sizeof(WCHAR));
    return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInstanceIdA(HDEVINFO set, PSP_DEVINFO_DATA device, PSTR buffer, DWORD size,
                                                    PDWORD required)
{
    WCHAR w[MAX_DEVICE_ID_LEN];
    DWORD need;
    if (!SetupDiGetDeviceInstanceIdW(set, device, w, MAX_DEVICE_ID_LEN, &need))
        return FALSE;
    DWORD bytes = (DWORD)WideCharToMultiByte(CP_ACP, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (required)
        *required = bytes;
    if (!buffer || size < bytes) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    WideCharToMultiByte(CP_ACP, 0, w, -1, buffer, (int)size, nullptr, nullptr);
    return TRUE;
}

static BOOL cr_result(CONFIGRET cr, DWORD missing)
{
    if (!cr)
        return TRUE;
    SetLastError(cr == CR_BUFFER_SMALL ? ERROR_INSUFFICIENT_BUFFER
                 : cr == CR_NO_SUCH_VALUE ? missing
                                          : CM_MapCrToWin32Err(cr, ERROR_INVALID_DATA));
    return FALSE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceRegistryPropertyW(HDEVINFO set, PSP_DEVINFO_DATA device, DWORD property,
                                                          PDWORD type, PBYTE buffer, DWORD size, PDWORD required)
{
    DEVICE_SET *s = set_of(set);
    DEVICE *d = s ? device_of(s, device) : nullptr;
    if (!d)
        return FALSE;
    if (property >= SPDRP_MAXIMUM_PROPERTY) {
        SetLastError(ERROR_INVALID_REG_PROPERTY);
        return FALSE;
    }
    ULONG length = buffer ? size : 0;
    CONFIGRET cr = CM_Get_DevNode_Registry_PropertyW(d->Inst, property + 1, type, buffer, &length, 0);
    if (required && (!cr || cr == CR_BUFFER_SMALL))
        *required = length;
    return cr_result(cr, ERROR_INVALID_DATA);
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceRegistryPropertyA(HDEVINFO set, PSP_DEVINFO_DATA device, DWORD property,
                                                          PDWORD type, PBYTE buffer, DWORD size, PDWORD required)
{
    DEVICE_SET *s = set_of(set);
    DEVICE *d = s ? device_of(s, device) : nullptr;
    if (!d)
        return FALSE;
    if (property >= SPDRP_MAXIMUM_PROPERTY) {
        SetLastError(ERROR_INVALID_REG_PROPERTY);
        return FALSE;
    }
    ULONG length = buffer ? size : 0;
    CONFIGRET cr = CM_Get_DevNode_Registry_PropertyA(d->Inst, property + 1, type, buffer, &length, 0);
    if (required && (!cr || cr == CR_BUFFER_SMALL))
        *required = length;
    return cr_result(cr, ERROR_INVALID_DATA);
}

WINSETUPAPI BOOL WINAPI SetupDiSetDeviceRegistryPropertyW(HDEVINFO set, PSP_DEVINFO_DATA device, DWORD property,
                                                          const BYTE *buffer, DWORD size)
{
    static const PCWSTR NAMES[] = {L"DeviceDesc", L"HardwareID", L"CompatibleIDs", nullptr, L"Service", nullptr,
                                   nullptr, L"Class", L"ClassGUID", L"Driver", L"ConfigFlags", L"Mfg",
                                   L"FriendlyName", L"LocationInformation"};
    DEVICE_SET *s = set_of(set);
    DEVICE *d = s ? device_of(s, device) : nullptr;
    if (!d)
        return FALSE;
    if (property >= RTL_NUMBER_OF(NAMES) || !NAMES[property]) {
        SetLastError(ERROR_INVALID_REG_PROPERTY);
        return FALSE;
    }
    WCHAR path[MAX_DEVICE_ID_LEN + 64] = L"SYSTEM\\CurrentControlSet\\Enum\\";
    lstrcatW(path, d->Id);
    HKEY key;
    LSTATUS error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_SET_VALUE, &key);
    if (!error) {
        DWORD type = property == SPDRP_HARDWAREID || property == SPDRP_COMPATIBLEIDS ? REG_MULTI_SZ
                     : property == SPDRP_CONFIGFLAGS                                ? REG_DWORD
                                                                                    : REG_SZ;
        error = buffer ? RegSetValueExW(key, NAMES[property], 0, type, buffer, size)
                       : RegDeleteValueW(key, NAMES[property]);
        RegCloseKey(key);
    }
    if (error) {
        SetLastError((DWORD)error);
        return FALSE;
    }
    return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetDevicePropertyW(HDEVINFO set, PSP_DEVINFO_DATA device, const DEVPROPKEY *key,
                                                  DEVPROPTYPE *type, PBYTE buffer, DWORD size, PDWORD required,
                                                  DWORD flags)
{
    DEVICE_SET *s = set_of(set);
    DEVICE *d = s ? device_of(s, device) : nullptr;
    if (!d)
        return FALSE;
    if (!key || !type || (!buffer && size)) {
        SetLastError(ERROR_INVALID_USER_BUFFER);
        return FALSE;
    }
    ULONG length = size;
    CONFIGRET cr = CM_Get_DevNode_PropertyW(d->Inst, key, type, buffer, &length, flags);
    if (required && (!cr || cr == CR_BUFFER_SMALL))
        *required = length;
    return cr_result(cr, ERROR_NOT_FOUND);
}

WINSETUPAPI BOOL WINAPI SetupDiGetDevicePropertyKeys(HDEVINFO set, PSP_DEVINFO_DATA device, DEVPROPKEY *keys,
                                                     DWORD count, PDWORD required, DWORD flags)
{
    DEVICE_SET *s = set_of(set);
    DEVICE *d = s ? device_of(s, device) : nullptr;
    if (!d)
        return FALSE;
    if (!keys && count) {
        SetLastError(ERROR_INVALID_USER_BUFFER);
        return FALSE;
    }
    ULONG length = count;
    CONFIGRET cr = CM_Get_DevNode_Property_Keys(d->Inst, keys, &length, flags);
    if (required && (!cr || cr == CR_BUFFER_SMALL))
        *required = length;
    return cr_result(cr, ERROR_NOT_FOUND);
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInterfacePropertyW(HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface,
                                                           const DEVPROPKEY *key, DEVPROPTYPE *type, PBYTE buffer,
                                                           DWORD size, PDWORD required, DWORD flags)
{
    DEVICE_SET *s = set_of(set);
    IFACE *f = s ? iface_of(s, iface) : nullptr;
    if (!f)
        return FALSE;
    if (!key || !type || (!buffer && size)) {
        SetLastError(ERROR_INVALID_USER_BUFFER);
        return FALSE;
    }
    ULONG length = size;
    CONFIGRET cr = CM_Get_Device_Interface_PropertyW(f->Path, key, type, buffer, &length, flags);
    if (required && (!cr || cr == CR_BUFFER_SMALL))
        *required = length;
    return cr_result(cr, ERROR_NOT_FOUND);
}

/* ------------------------------------------------------------------ registry keys */

static HKEY device_key(DEVICE *d, DWORD type, REGSAM access, BOOL create)
{
    WCHAR path[MAX_DEVICE_ID_LEN + 96];
    if (type == DIREG_DRV) {
        /* the driver key, named by the device's Driver value. */
        WCHAR driver[128];
        ULONG size = sizeof(driver);
        if (CM_Get_DevNode_Registry_PropertyW(d->Inst, CM_DRP_DRIVER, nullptr, driver, &size, 0)) {
            SetLastError(ERROR_KEY_DOES_NOT_EXIST);
            return INVALID_HANDLE_VALUE;
        }
        lstrcpyW(path, L"SYSTEM\\CurrentControlSet\\Control\\Class\\");
        lstrcatW(path, driver);
    } else {
        lstrcpyW(path, L"SYSTEM\\CurrentControlSet\\Enum\\");
        lstrcatW(path, d->Id);
        lstrcatW(path, L"\\Device Parameters");
    }
    HKEY key;
    LSTATUS error = create ? RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, nullptr, 0, access, nullptr, &key, nullptr)
                           : RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, access, &key);
    if (error) {
        SetLastError(error == ERROR_FILE_NOT_FOUND ? ERROR_KEY_DOES_NOT_EXIST : (DWORD)error);
        return INVALID_HANDLE_VALUE;
    }
    return key;
}

WINSETUPAPI HKEY WINAPI SetupDiOpenDevRegKey(HDEVINFO set, PSP_DEVINFO_DATA device, DWORD scope, DWORD profile,
                                             DWORD type, REGSAM access)
{
    DEVICE_SET *s = set_of(set);
    DEVICE *d = s ? device_of(s, device) : nullptr;
    if (!d)
        return INVALID_HANDLE_VALUE;
    if ((scope != DICS_FLAG_GLOBAL && scope != DICS_FLAG_CONFIGSPECIFIC) || (type != DIREG_DEV && type != DIREG_DRV)) {
        SetLastError(ERROR_INVALID_FLAGS);
        return INVALID_HANDLE_VALUE;
    }
    return device_key(d, type, access, FALSE);
}

WINSETUPAPI HKEY WINAPI SetupDiCreateDevRegKeyW(HDEVINFO set, PSP_DEVINFO_DATA device, DWORD scope, DWORD profile,
                                                DWORD type, PVOID inf, PCWSTR section)
{
    DEVICE_SET *s = set_of(set);
    DEVICE *d = s ? device_of(s, device) : nullptr;
    if (!d)
        return INVALID_HANDLE_VALUE;
    if ((scope != DICS_FLAG_GLOBAL && scope != DICS_FLAG_CONFIGSPECIFIC) || (type != DIREG_DEV && type != DIREG_DRV)) {
        SetLastError(ERROR_INVALID_FLAGS);
        return INVALID_HANDLE_VALUE;
    }
    return device_key(d, type, KEY_ALL_ACCESS, TRUE);
}

/* windows keeps an interface's settings under DeviceClasses, with the path's \\?\ written ##?#. */
static HKEY interface_key(IFACE *f, REGSAM access, BOOL create)
{
    WCHAR path[MAX_PATH_CHARS + 160] = L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses\\";
    PCWSTR brace = f->Path;
    for (PCWSTR p = f->Path; *p; p++)
        if (*p == L'{')
            brace = p;
    lstrcatW(path, brace);
    lstrcatW(path, L"\\##?#");
    lstrcatW(path, f->Path + 4);
    lstrcatW(path, L"\\#\\Device Parameters");
    HKEY key;
    LSTATUS error = create ? RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, nullptr, 0, access, nullptr, &key, nullptr)
                           : RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, access, &key);
    if (error) {
        SetLastError((DWORD)error);
        return INVALID_HANDLE_VALUE;
    }
    return key;
}

WINSETUPAPI HKEY WINAPI SetupDiCreateDeviceInterfaceRegKeyW(HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface,
                                                            DWORD reserved, REGSAM access, PVOID inf, PCWSTR section)
{
    DEVICE_SET *s = set_of(set);
    IFACE *f = s ? iface_of(s, iface) : nullptr;
    return f ? interface_key(f, access, TRUE) : INVALID_HANDLE_VALUE;
}

WINSETUPAPI HKEY WINAPI SetupDiOpenDeviceInterfaceRegKey(HDEVINFO set, PSP_DEVICE_INTERFACE_DATA iface, DWORD reserved,
                                                         REGSAM access)
{
    DEVICE_SET *s = set_of(set);
    IFACE *f = s ? iface_of(s, iface) : nullptr;
    return f ? interface_key(f, access, FALSE) : INVALID_HANDLE_VALUE;
}

/*
 * the key of a class, or the key that holds the classes when none is named. the installer keys are the classes of
 * devices and the interface keys the classes of device interfaces.
 */
#define ERROR_CLASS_KEY_MISSING ((DWORD)0xE0000206)
#define ERROR_INTERFACE_CLASS_KEY_MISSING ((DWORD)0xE000021E)
#define DIOCR_INSTALLER 1
#define DIOCR_INTERFACE 2

WINSETUPAPI HKEY WINAPI SetupDiOpenClassRegKeyExW(const GUID *guid, REGSAM access, DWORD flags, PCWSTR machine,
                                                  PVOID reserved)
{
    if (reserved) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    if (flags != DIOCR_INSTALLER && flags != DIOCR_INTERFACE) {
        SetLastError(ERROR_INVALID_FLAGS);
        return INVALID_HANDLE_VALUE;
    }
    if (machine && *machine) {
        SetLastError(ERROR_INVALID_MACHINENAME);
        return INVALID_HANDLE_VALUE;
    }
    WCHAR path[128] = L"SYSTEM\\CurrentControlSet\\Control\\";
    lstrcatW(path, flags == DIOCR_INSTALLER ? L"Class" : L"DeviceClasses");
    if (guid) {
        WCHAR text[48];
        _snwprintf(text, RTL_NUMBER_OF(text), L"\\{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", guid->Data1, guid->Data2, guid->Data3,
                  guid->Data4[0], guid->Data4[1], guid->Data4[2], guid->Data4[3], guid->Data4[4], guid->Data4[5],
                  guid->Data4[6], guid->Data4[7]);
        lstrcatW(path, text);
    }
    HKEY key;
    LSTATUS error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, access, &key);
    if (error) {
        if (error == ERROR_FILE_NOT_FOUND && guid)
            SetLastError(flags == DIOCR_INSTALLER ? ERROR_CLASS_KEY_MISSING : ERROR_INTERFACE_CLASS_KEY_MISSING);
        else
            SetLastError((DWORD)error);
        return INVALID_HANDLE_VALUE;
    }
    SetLastError(0);
    return key;
}

WINSETUPAPI HKEY WINAPI SetupDiOpenClassRegKey(const GUID *guid, REGSAM access)
{
    return SetupDiOpenClassRegKeyExW(guid, access, DIOCR_INSTALLER, nullptr, nullptr);
}

/*
 * drivers are matched to devices by the information files of installed driver packages, and none is installed here, so
 * the lists are built empty and have nothing to count, enumerate or describe.
 */
WINSETUPAPI BOOL WINAPI SetupDiBuildDriverInfoList(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  DWORD type
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = nullptr;
  if (device && !(d = device_of(s, device))) {
    return FALSE;
  }

  DRIVER_LIST *list = driver_list_of(s, d, type);
  if (!list) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  clear_driver_list(list);

  SP_DEVINSTALL_PARAMS_W *ip;
  if (d) {
    if (!d->HasInstallParams) {
      if (s->HasInstallParams) {
        d->InstallParams = s->InstallParams;
      }
      else {
        memset(&d->InstallParams, 0, sizeof(d->InstallParams));
        d->InstallParams.cbSize = sizeof(d->InstallParams);
      }

      d->HasInstallParams = TRUE;
    }

    ip = &d->InstallParams;
  }
  else {
    if (!s->HasInstallParams) {
      memset(&s->InstallParams, 0, sizeof(s->InstallParams));
      s->InstallParams.cbSize = sizeof(s->InstallParams);
      s->HasInstallParams = TRUE;
    }

    ip = &s->InstallParams;
  }

  if ((ip->Flags & DI_ENUMSINGLEINF) && ip->DriverPath[0]) {
    load_single_inf_drivers(list, type, ip->DriverPath);
  }

  ip->Flags |= (type == 1) ? DI_DIDCLASS : DI_DIDCOMPAT;

  return TRUE;
}

static BOOL setup_enum_driver_info(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  DWORD type,
  DWORD index,
  PVOID driver,
  BOOL ansi
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = nullptr;
  if (device && !(d = device_of(s, device))) {
    return FALSE;
  }

  DRIVER_LIST *list = driver_list_of(s, d, type);
  if (!list) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (!driver) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  DWORD cb = *(const DWORD *)driver;
  if (ansi) {
    if (cb != sizeof(SP_DRVINFO_DATA_V1_A_EX) && cb != sizeof(SP_DRVINFO_DATA_V2_A_EX)) {
      SetLastError(ERROR_INVALID_USER_BUFFER);
      return FALSE;
    }
  } else {
    if (cb != sizeof(SP_DRVINFO_DATA_V1_W) && cb != sizeof(SP_DRVINFO_DATA_V2_W)) {
      SetLastError(ERROR_INVALID_USER_BUFFER);
      return FALSE;
    }
  }

  if (index >= list->Count) {
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
  }

  SP_DRVINFO_DATA_V2_W wide = {0};
  wide.cbSize = sizeof(wide);
  fill_drvinfo_w(&list->Items[index], index, &wide);
  if (!ansi) {
    PSP_DRVINFO_DATA_V2_W out = driver;
    out->DriverType = wide.DriverType;
    out->Reserved = wide.Reserved;
    lstrcpynW(out->Description, wide.Description, LINE_LEN);
    lstrcpynW(out->MfgName, wide.MfgName, LINE_LEN);
    lstrcpynW(out->ProviderName, wide.ProviderName, LINE_LEN);
    if (cb == sizeof(SP_DRVINFO_DATA_V2_W)) {
      out->DriverDate = wide.DriverDate;
      out->DriverVersion = wide.DriverVersion;
    }
    return TRUE;
  }
  SP_DRVINFO_DATA_V2_A_EX *out = driver;
  out->DriverType = wide.DriverType;
  out->Reserved = wide.Reserved;
  WideCharToMultiByte(CP_ACP, 0, wide.Description, -1, out->Description, LINE_LEN, nullptr, nullptr);
  WideCharToMultiByte(CP_ACP, 0, wide.MfgName, -1, out->MfgName, LINE_LEN, nullptr, nullptr);
  WideCharToMultiByte(CP_ACP, 0, wide.ProviderName, -1, out->ProviderName, LINE_LEN, nullptr, nullptr);
  if (cb == sizeof(SP_DRVINFO_DATA_V2_A_EX)) {
    out->DriverDate = wide.DriverDate;
    out->DriverVersion = wide.DriverVersion;
  }
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiEnumDriverInfoW(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  DWORD type,
  DWORD index,
  PVOID driver
) {
  return setup_enum_driver_info(set, device, type, index, driver, FALSE);
}

WINSETUPAPI BOOL WINAPI SetupDiGetDriverInstallParamsW(HDEVINFO set, PSP_DEVINFO_DATA device, PVOID driver, PVOID params)
{
    DEVICE_SET *s = set_of(set);
    if (!s)
        return FALSE;
    if (device && !device_of(s, device))
        return FALSE;
    /* the driver is one of the list, and the list has none. */
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

/* The lists above contain no records, so these failure paths never read or write encoded driver strings.
 * If driver-package enumeration is added, the ANSI entry points will need their own record conversion. */
WINSETUPAPI BOOL WINAPI SetupDiEnumDriverInfoA(HDEVINFO set, PSP_DEVINFO_DATA device, DWORD type, DWORD index,
                                               PVOID driver)
{
    return setup_enum_driver_info(set, device, type, index, driver, TRUE);
}

WINSETUPAPI BOOL WINAPI SetupDiGetDriverInstallParamsA(HDEVINFO set, PSP_DEVINFO_DATA device, PVOID driver, PVOID params)
{
    return SetupDiGetDriverInstallParamsW(set, device, driver, params);
}

/* no class installers run: succeed as for a device already set up. */
WINSETUPAPI BOOL WINAPI SetupDiCallClassInstaller(DI_FUNCTION function, HDEVINFO set, PSP_DEVINFO_DATA device)
{
    DEVICE_SET *s = set_of(set);
    if (!s)
        return FALSE;
    if (device && !device_of(s, device))
        return FALSE;
    return TRUE;
}

/*
 * finds or adds a symbolic link's interface and its device. paths compare case-insensitively.
 */
WINSETUPAPI BOOL WINAPI SetupDiOpenDeviceInterfaceW(HDEVINFO set, PCWSTR path, DWORD flags,
                                                    PSP_DEVICE_INTERFACE_DATA data)
{
    DEVICE_SET *s = set_of(set);
    if (!s)
        return FALSE;
    if (!path || (flags & ~DIODI_NO_ADD)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (data && data->cbSize != sizeof(*data)) {
        SetLastError(ERROR_INVALID_USER_BUFFER);
        return FALSE;
    }
    BYTE query[sizeof(MIME_PNP_REQUEST) + MAX_DEVICE_ID_LEN * sizeof(WCHAR)] = {};
    MIME_PNP_REQUEST *q = (MIME_PNP_REQUEST *)query;
    lstrcpynW(q->Instance, path, RTL_NUMBER_OF(q->Instance));
    if (!NT_SUCCESS(NtPlugPlayControl(MIME_PNP_INTERFACE_DEVICE, q, sizeof(query)))) {
        SetLastError(ERROR_NO_SUCH_DEVICE_INTERFACE);
        return FALSE;
    }
    if (s->HasClass && !same_guid(&s->Class, &q->Class)) {
        SetLastError(ERROR_CLASS_MISMATCH);
        return FALSE;
    }
    DWORD index = ~0u;
    for (DWORD i = 0; i < s->IfaceCount; i++)
        if (!lstrcmpiW(s->Ifaces[i].Path, path))
            index = i;
    if (index == ~0u) {
        DEVPROPTYPE type;
        WCHAR id[MAX_DEVICE_ID_LEN];
        ULONG size = sizeof(id);
        if (CM_Get_Device_Interface_PropertyW(path, &DEVPKEY_Device_InstanceId, &type, (PBYTE)id, &size, 0)) {
            SetLastError(ERROR_NO_SUCH_DEVICE_INTERFACE);
            return FALSE;
        }
        DWORD device = add_device(s, id);
        if (device == ~0u || !grow((void **)&s->Ifaces, &s->IfaceCapacity, s->IfaceCount, sizeof(IFACE))) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return FALSE;
        }
        index = s->IfaceCount++;
        IFACE *f = &s->Ifaces[index];
        lstrcpynW(f->Path, path, MAX_PATH_CHARS);
        f->Device = device;
        f->Class = q->Class;
    }
    if (data) {
        data->InterfaceClassGuid = s->Ifaces[index].Class;
        data->Flags = SPINT_ACTIVE;
        data->Reserved = index + 1;
    }
    return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiOpenDeviceInterfaceA(HDEVINFO set, PCSTR path, DWORD flags,
                                                    PSP_DEVICE_INTERFACE_DATA data)
{
    WCHAR w[MAX_PATH_CHARS];
    if (path)
        MultiByteToWideChar(CP_ACP, 0, path, -1, w, MAX_PATH_CHARS);
    return SetupDiOpenDeviceInterfaceW(set, path ? w : nullptr, flags, data);
}

/* ---------------------------------------------------------------- device setup classes */

#ifndef ERROR_INVALID_CLASS
#define ERROR_INVALID_CLASS ((DWORD)0xE0000203)
#endif

#define CLASS_KEY L"SYSTEM\\CurrentControlSet\\Control\\Class"

static BOOL hex_digits(const WCHAR *s, int count, DWORD *value)
{
    DWORD v = 0;
    for (int i = 0; i < count; i++) {
        WCHAR c = s[i];
        DWORD d = c >= L'0' && c <= L'9' ? (DWORD)(c - L'0') : c >= L'a' && c <= L'f' ? (DWORD)(c - L'a' + 10)
                  : c >= L'A' && c <= L'F' ? (DWORD)(c - L'A' + 10) : 0xFFFFFFFFu;
        if (d == 0xFFFFFFFFu)
            return FALSE;
        v = v << 4 | d;
    }
    *value = v;
    return TRUE;
}

/* class keys are named {00000000-0000-0000-0000-000000000000}. */
static BOOL guid_from_key_name(const WCHAR *s, GUID *guid)
{
    if (wcslen(s) != 38 || s[0] != L'{' || s[9] != L'-' || s[14] != L'-' || s[19] != L'-' || s[24] != L'-' || s[37] != L'}')
        return FALSE;
    DWORD a, b, c, d[8];
    if (!hex_digits(s + 1, 8, &a) || !hex_digits(s + 10, 4, &b) || !hex_digits(s + 15, 4, &c) ||
        !hex_digits(s + 20, 2, &d[0]) || !hex_digits(s + 22, 2, &d[1]))
        return FALSE;
    for (int i = 0; i < 6; i++)
        if (!hex_digits(s + 25 + i * 2, 2, &d[2 + i]))
            return FALSE;
    guid->Data1 = a;
    guid->Data2 = (WORD)b;
    guid->Data3 = (WORD)c;
    for (int i = 0; i < 8; i++)
        guid->Data4[i] = (BYTE)d[i];
    return TRUE;
}

/*
 * the classes whose Class value matches the name, case-insensitively. the count is always returned, and a short list
 * is filled as far as it goes with ERROR_INSUFFICIENT_BUFFER. an unknown name finds none without error, a guess.
 * remote machines are not reachable.
 */
WINSETUPAPI BOOL WINAPI SetupDiClassGuidsFromNameExW(PCWSTR name, GUID *list, DWORD size, PDWORD required, PCWSTR machine,
                                                    PVOID reserved)
{
    if (!name || (size && !list) || !required || reserved || (!list && size)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (machine && *machine) {
        SetLastError(ERROR_INVALID_MACHINENAME);
        return FALSE;
    }
    *required = 0;
    HKEY classes;
    LSTATUS status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, CLASS_KEY, 0, KEY_READ, &classes);
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND)
        return TRUE;
    if (status != ERROR_SUCCESS) {
        SetLastError((DWORD)status);
        return FALSE;
    }
    BOOL room = TRUE;
    for (DWORD i = 0;; i++) {
        WCHAR key[64];
        DWORD key_chars = RTL_NUMBER_OF(key);
        status = RegEnumKeyExW(classes, i, key, &key_chars, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS)
            break;
        if (status != ERROR_SUCCESS)
            continue;
        GUID guid;
        if (!guid_from_key_name(key, &guid))
            continue;
        HKEY class_key;
        if (RegOpenKeyExW(classes, key, 0, KEY_QUERY_VALUE, &class_key) != ERROR_SUCCESS)
            continue;
        WCHAR value[128];
        DWORD bytes = sizeof(value) - sizeof(WCHAR), type = 0;
        if (RegQueryValueExW(class_key, L"Class", nullptr, &type, (LPBYTE)value, &bytes) == ERROR_SUCCESS &&
            type == REG_SZ) {
            value[bytes / sizeof(WCHAR)] = 0;
            if (!_wcsicmp(value, name)) {
                if (*required < size)
                    list[*required] = guid;
                else
                    room = FALSE;
                (*required)++;
            }
        }
        RegCloseKey(class_key);
    }
    RegCloseKey(classes);
    if (!room) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    return TRUE;
}

/*
 * the name of a device class: the Class value of its key below the class folder, which is the name the class goes by
 * in the setup files. remote machines are not reachable, a class without a key is unknown.
 */
WINSETUPAPI BOOL WINAPI SetupDiClassNameFromGuidExW(const GUID *guid, PWSTR name, DWORD size, PDWORD required,
                                                    PCWSTR machine, PVOID reserved)
{
    if (!guid || (size && !name) || reserved) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (machine && *machine) {
        SetLastError(ERROR_INVALID_MACHINENAME);
        return FALSE;
    }
    WCHAR path[128], text[64];
    _snwprintf(path, RTL_NUMBER_OF(path), CLASS_KEY L"\\{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
               guid->Data1, guid->Data2, guid->Data3, guid->Data4[0], guid->Data4[1], guid->Data4[2], guid->Data4[3],
               guid->Data4[4], guid->Data4[5], guid->Data4[6], guid->Data4[7]);
    path[RTL_NUMBER_OF(path) - 1] = 0;
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        SetLastError(ERROR_INVALID_CLASS);
        return FALSE;
    }
    DWORD bytes = sizeof(text) - sizeof(WCHAR), type = 0;
    LSTATUS status = RegQueryValueExW(key, L"Class", nullptr, &type, (LPBYTE)text, &bytes);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS || type != REG_SZ) {
        SetLastError(ERROR_INVALID_CLASS);
        return FALSE;
    }
    text[bytes / sizeof(WCHAR)] = 0;
    DWORD needed = (DWORD)wcslen(text) + 1;
    if (required)
        *required = needed;
    if (size < needed) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(name, text, needed * sizeof(WCHAR));
    return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiClassNameFromGuidW(const GUID *guid, PWSTR name, DWORD size, PDWORD required)
{
    return SetupDiClassNameFromGuidExW(guid, name, size, required, nullptr, nullptr);
}

WINSETUPAPI BOOL WINAPI SetupDiClassNameFromGuidExA(const GUID *guid, PSTR name, DWORD size, PDWORD required,
                                                    PCSTR machine, PVOID reserved)
{
    WCHAR wide[64], wide_machine[MAX_PATH];
    DWORD needed = 0;
    if (machine && !MultiByteToWideChar(CP_ACP, 0, machine, -1, wide_machine, RTL_NUMBER_OF(wide_machine)))
        return FALSE;
    if (!SetupDiClassNameFromGuidExW(guid, wide, RTL_NUMBER_OF(wide), &needed, machine ? wide_machine : nullptr,
                                     reserved))
        return FALSE;
    int bytes = WideCharToMultiByte(CP_ACP, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (required)
        *required = (DWORD)bytes;
    if (!name || size < (DWORD)bytes) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    WideCharToMultiByte(CP_ACP, 0, wide, -1, name, (int)size, nullptr, nullptr);
    return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassDescriptionA(const GUID *guid, PSTR description, DWORD size, PDWORD required)
{
    if (!guid || (size && !description)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    HKEY key = SetupDiOpenClassRegKey(guid, KEY_QUERY_VALUE);
    if (key == INVALID_HANDLE_VALUE)
        return FALSE;
    WCHAR text[256];
    DWORD bytes = sizeof(text) - sizeof(WCHAR), type = 0;
    LSTATUS status = RegQueryValueExW(key, nullptr, nullptr, &type, (LPBYTE)text, &bytes);
    if (status == ERROR_FILE_NOT_FOUND) {
        /* Built-in device classes may have only their class name. */
        bytes = sizeof(text) - sizeof(WCHAR);
        status = RegQueryValueExW(key, L"Class", nullptr, &type, (LPBYTE)text, &bytes);
    }
    RegCloseKey(key);
    if (status || type != REG_SZ || bytes % sizeof(WCHAR)) {
        SetLastError(status ? status : ERROR_INVALID_DATA);
        return FALSE;
    }
    text[bytes / sizeof(WCHAR)] = 0;
    int needed = WideCharToMultiByte(CP_ACP, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (!needed)
        return FALSE;
    if (required)
        *required = (DWORD)needed;
    if (size < (DWORD)needed) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    return WideCharToMultiByte(CP_ACP, 0, text, -1, description, needed, nullptr, nullptr) != 0;
}

WINSETUPAPI BOOL WINAPI SetupDiClassNameFromGuidA(const GUID *guid, PSTR name, DWORD size, PDWORD required)
{
    return SetupDiClassNameFromGuidExA(guid, name, size, required, nullptr, nullptr);
}

WINSETUPAPI HDEVINFO WINAPI SetupDiCreateDeviceInfoListExW(const GUID *guid, HWND parent, PCWSTR machine,
                                                           PVOID reserved)
{
    if (machine && *machine) {
        SetLastError(ERROR_INVALID_MACHINENAME);
        return INVALID_HANDLE_VALUE;
    }
    if (reserved) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    return SetupDiCreateDeviceInfoList(guid, parent);
}

WINSETUPAPI HDEVINFO WINAPI SetupDiCreateDeviceInfoListExA(const GUID *guid, HWND parent, PCSTR machine,
                                                           PVOID reserved)
{
    WCHAR wide[MAX_PATH];
    if (machine && !MultiByteToWideChar(CP_ACP, 0, machine, -1, wide, RTL_NUMBER_OF(wide)))
        return INVALID_HANDLE_VALUE;
    return SetupDiCreateDeviceInfoListExW(guid, parent, machine ? wide : nullptr, reserved);
}

WINSETUPAPI BOOL WINAPI SetupDiClassGuidsFromNameW(PCWSTR name, GUID *list, DWORD size, PDWORD required)
{
    return SetupDiClassGuidsFromNameExW(name, list, size, required, nullptr, nullptr);
}

WINSETUPAPI BOOL WINAPI SetupDiClassGuidsFromNameExA(PCSTR name, GUID *list, DWORD size, PDWORD required, PCSTR machine,
                                                    PVOID reserved)
{
    WCHAR wide[128], wide_machine[MAX_PATH];
    if (!name) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!MultiByteToWideChar(CP_ACP, 0, name, -1, wide, RTL_NUMBER_OF(wide)))
        return FALSE;
    if (machine && !MultiByteToWideChar(CP_ACP, 0, machine, -1, wide_machine, RTL_NUMBER_OF(wide_machine)))
        return FALSE;
    return SetupDiClassGuidsFromNameExW(wide, list, size, required, machine ? wide_machine : nullptr, reserved);
}

WINSETUPAPI BOOL WINAPI SetupDiClassGuidsFromNameA(PCSTR name, GUID *list, DWORD size, PDWORD required)
{
    return SetupDiClassGuidsFromNameExA(name, list, size, required, nullptr, nullptr);
}

/* The local class-install setter rejects requests, so there are no parameters to retrieve. */
WINSETUPAPI BOOL WINAPI SetupDiGetClassInstallParamsW(HDEVINFO set, PSP_DEVINFO_DATA device,
                                                      PSP_CLASSINSTALL_HEADER params, DWORD size, PDWORD required)
{
    PVOID *kept;
    DWORD *kept_size;
    if (!class_params(set, device, &kept, &kept_size))
        return FALSE;
    if (!*kept) {
        SetLastError(ERROR_NO_CLASSINSTALL_PARAMS);
        return FALSE;
    }
    if (bad_header(params, size))
        return FALSE;
    if (required)
        *required = *kept_size;
    if (size < *kept_size) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(params, *kept, *kept_size);
    return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassInstallParamsA(HDEVINFO set, PSP_DEVINFO_DATA device,
                                                      PSP_CLASSINSTALL_HEADER params, DWORD size, PDWORD required)
{
    return SetupDiGetClassInstallParamsW(set, device, params, size, required);
}

/* No class-install provider is available. Do not accept parameters that a
 * later class-installer call could mistake for an applied state change. */
WINSETUPAPI BOOL WINAPI SetupDiSetClassInstallParamsW(HDEVINFO set, PSP_DEVINFO_DATA device,
                                                      PSP_CLASSINSTALL_HEADER params, DWORD size)
{
    PVOID *kept;
    DWORD *kept_size;
    if (!class_params(set, device, &kept, &kept_size) || bad_header(params, size))
        return FALSE;
    PVOID copy = nullptr;
    if (params) {
        if (!(copy = HeapAlloc(GetProcessHeap(), 0, size))) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return FALSE;
        }
        memcpy(copy, params, size);
    }
    HeapFree(GetProcessHeap(), 0, *kept);
    *kept = copy;
    *kept_size = params ? size : 0;
    return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiSetClassInstallParamsA(HDEVINFO set, PSP_DEVINFO_DATA device,
                                                      PSP_CLASSINSTALL_HEADER params, DWORD size)
{
    return SetupDiSetClassInstallParamsW(set, device, params, size);
}

/* ---- B8 upstream additions ---- */

static void clear_driver_list(DRIVER_LIST *list)
{
  if (list->Items) {
    HeapFree(GetProcessHeap(), 0, list->Items);
  }

  list->Items = nullptr;
  list->Count = 0;
  list->Capacity = 0;
  list->Selected = -1;
}

static DRIVER_LIST *driver_list_of(
  DEVICE_SET *s,
  DEVICE *d,
  DWORD type
) {
  if (type == 1) {
    return d ? &d->ClassDrivers : &s->ClassDrivers;
  }

  if (type == 2 && d) {
    return &d->CompatDrivers;
  }

  return nullptr;
}

static void parse_driver_ver(
  PCWSTR date_str,
  PCWSTR ver_str,
  FILETIME *ft,
  DWORDLONG *ver
) {
  *ft = (FILETIME){0};
  *ver = 0;

  if (date_str && *date_str) {
    DWORD vals[3] = {0, 0, 0};
    int idx = 0;
    for (PCWSTR p = date_str; *p && idx < 3; p++) {
      if (*p >= L'0' && *p <= L'9') {
        vals[idx] = vals[idx] * 10 + (DWORD)(*p - L'0');
      }
      else if (*p == L'/' || *p == L'-') {
        idx++;
      }
    }

    if (idx == 2 && vals[0] >= 1 && vals[0] <= 12 &&
        vals[1] >= 1 && vals[1] <= 31 && vals[2] >= 1601) {
      SYSTEMTIME st = {0};
      st.wYear = (WORD)vals[2];
      st.wMonth = (WORD)vals[0];
      st.wDay = (WORD)vals[1];
      SystemTimeToFileTime(&st, ft);
    }
  }

  if (ver_str && *ver_str) {
    DWORD parts[4] = {0, 0, 0, 0};
    int idx = 0;
    for (PCWSTR p = ver_str; *p && idx < 4; p++) {
      if (*p >= L'0' && *p <= L'9') {
        parts[idx] = parts[idx] * 10 + (DWORD)(*p - L'0');
      }
      else if (*p == L'.') {
        idx++;
      }
    }

    *ver = ((DWORDLONG)(parts[0] & 0xFFFFu) << 48) |
           ((DWORDLONG)(parts[1] & 0xFFFFu) << 32) |
           ((DWORDLONG)(parts[2] & 0xFFFFu) << 16) |
           (DWORDLONG)(parts[3] & 0xFFFFu);
  }
}

static void load_single_inf_drivers(
  DRIVER_LIST *list,
  DWORD type,
  PCWSTR inf_path
) {
  HINF inf = SetupOpenInfFileW(
    inf_path, nullptr, INF_STYLE_WIN4 | INF_STYLE_OLDNT, nullptr
  );
  if (inf == INVALID_HANDLE_VALUE) {
    return;
  }

  WCHAR provider[LINE_LEN] = {0};
  WCHAR date_str[64] = {0};
  WCHAR ver_str[64] = {0};
  INFCONTEXT ctx;

  if (SetupFindFirstLineW(inf, L"Version", L"Provider", &ctx)) {
    SetupGetStringFieldW(&ctx, 1, provider, LINE_LEN, nullptr);
  }

  if (SetupFindFirstLineW(inf, L"Version", L"DriverVer", &ctx)) {
    SetupGetStringFieldW(&ctx, 1, date_str, RTL_NUMBER_OF(date_str), nullptr);
    SetupGetStringFieldW(&ctx, 2, ver_str, RTL_NUMBER_OF(ver_str), nullptr);
  }

  FILETIME drv_date;
  DWORDLONG drv_ver;
  parse_driver_ver(date_str, ver_str, &drv_date, &drv_ver);

  if (SetupFindFirstLineW(inf, L"Manufacturer", nullptr, &ctx)) {
    do {
      WCHAR mfg[LINE_LEN] = {0};
      WCHAR models_base[LINE_LEN] = {0};
      SetupGetStringFieldW(&ctx, 0, mfg, LINE_LEN, nullptr);
      SetupGetStringFieldW(&ctx, 1, models_base, LINE_LEN, nullptr);
      if (!models_base[0]) {
        continue;
      }

      WCHAR models_sec[LINE_LEN] = {0};
      DWORD fields = SetupGetFieldCount(&ctx);
      BOOL found_sec = FALSE;
      for (DWORD f = 2; f <= fields && !found_sec; f++) {
        WCHAR deco[64] = {0};
        if (SetupGetStringFieldW(&ctx, f, deco, RTL_NUMBER_OF(deco), nullptr) &&
            deco[0]) {
          lstrcpynW(models_sec, models_base, LINE_LEN);
          if (lstrlenW(models_sec) + 1 + lstrlenW(deco) < LINE_LEN) {
            lstrcatW(models_sec, L".");
            lstrcatW(models_sec, deco);
            INFCONTEXT mctx;
            if (SetupFindFirstLineW(inf, models_sec, nullptr, &mctx)) {
              found_sec = TRUE;
            }
          }
        }
      }

      if (!found_sec) {
        lstrcpynW(models_sec, models_base, LINE_LEN);
      }

      INFCONTEXT mctx;
      if (!SetupFindFirstLineW(inf, models_sec, nullptr, &mctx)) {
        continue;
      }

      do {
        if (!grow((void **)&list->Items, &list->Capacity,
                  list->Count, sizeof(DRIVER_ENTRY))) {
          break;
        }

        DRIVER_ENTRY *e = &list->Items[list->Count++];
        memset(e, 0, sizeof(*e));
        e->DriverType = type;
        SetupGetStringFieldW(&mctx, 0, e->Description, LINE_LEN, nullptr);
        SetupGetStringFieldW(&mctx, 1, e->SectionName, LINE_LEN, nullptr);
        SetupGetStringFieldW(&mctx, 2, e->HardwareID, LINE_LEN, nullptr);
        lstrcpynW(e->MfgName, mfg, LINE_LEN);
        lstrcpynW(e->ProviderName, provider, LINE_LEN);
        lstrcpynW(e->InfFileName, inf_path, MAX_PATH);
        e->DriverDate = drv_date;
        e->DriverVersion = drv_ver;
      } while (SetupFindNextLine(&mctx, &mctx));
    } while (SetupFindNextLine(&ctx, &ctx));
  }

  SetupCloseInfFile(inf);
}

static void fill_drvinfo_w(
  const DRIVER_ENTRY *e,
  DWORD index,
  PSP_DRVINFO_DATA_V2_W out
) {
  out->DriverType = e->DriverType;
  out->Reserved = (ULONG_PTR)(index + 1);
  lstrcpynW(out->Description, e->Description, LINE_LEN);
  lstrcpynW(out->MfgName, e->MfgName, LINE_LEN);
  lstrcpynW(out->ProviderName, e->ProviderName, LINE_LEN);
  if (out->cbSize == sizeof(SP_DRVINFO_DATA_V2_W)) {
    out->DriverDate = e->DriverDate;
    out->DriverVersion = e->DriverVersion;
  }
}

WINSETUPAPI BOOL WINAPI SetupDiDestroyDriverInfoList(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  DWORD type
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = nullptr;
  if (device && !(d = device_of(s, device))) {
    return FALSE;
  }

  DRIVER_LIST *list = driver_list_of(s, d, type);
  if (!list) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  clear_driver_list(list);

  SP_DEVINSTALL_PARAMS_W *ip = d ? &d->InstallParams : &s->InstallParams;
  ip->Flags &= ~((type == 1) ? DI_DIDCLASS : DI_DIDCOMPAT);
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetDriverInfoDetailW(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  PVOID driver,
  PVOID detail,
  DWORD detail_size,
  PDWORD required
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = nullptr;
  if (device && !(d = device_of(s, device))) {
    return FALSE;
  }

  PSP_DRVINFO_DATA_V2_W drv = driver;
  if (!drv || (drv->cbSize != sizeof(SP_DRVINFO_DATA_V1_W) &&
               drv->cbSize != sizeof(SP_DRVINFO_DATA_V2_W))) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  DRIVER_LIST *list = driver_list_of(s, d, drv->DriverType);
  if (!list || drv->Reserved == 0 || drv->Reserved > list->Count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  const DRIVER_ENTRY *e = &list->Items[drv->Reserved - 1];
  DWORD hwid_chars = (DWORD)lstrlenW(e->HardwareID);
  DWORD extra_chars = hwid_chars ? hwid_chars + 2 : 2;
  DWORD need = (DWORD)offsetof(SP_DRVINFO_DETAIL_DATA_W, HardwareID) +
               extra_chars * sizeof(WCHAR);
  if (need < sizeof(SP_DRVINFO_DETAIL_DATA_W)) {
    need = sizeof(SP_DRVINFO_DETAIL_DATA_W);
  }

  if (required) {
    *required = need;
  }

  if (!detail) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }

  PSP_DRVINFO_DETAIL_DATA_W out = detail;
  if (out->cbSize != sizeof(SP_DRVINFO_DETAIL_DATA_W)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  if (detail_size < sizeof(SP_DRVINFO_DETAIL_DATA_W)) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }

  out->InfDate = e->DriverDate;
  out->CompatIDsOffset = hwid_chars ? hwid_chars + 1 : 0;
  out->CompatIDsLength = 0;
  out->Reserved = drv->Reserved;
  lstrcpynW(out->SectionName, e->SectionName, LINE_LEN);
  lstrcpynW(out->InfFileName, e->InfFileName, MAX_PATH);
  lstrcpynW(out->DrvDescription, e->Description, LINE_LEN);

  if (detail_size < need) {
    out->HardwareID[0] = 0;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }

  if (hwid_chars) {
    memcpy(out->HardwareID, e->HardwareID, (hwid_chars + 1) * sizeof(WCHAR));
    out->HardwareID[hwid_chars + 1] = 0;
  }
  else {
    out->HardwareID[0] = 0;
    out->HardwareID[1] = 0;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetSelectedDriverW(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  PVOID driver
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = nullptr;
  if (device && !(d = device_of(s, device))) {
    return FALSE;
  }

  PSP_DRVINFO_DATA_V2_W out = driver;
  if (!out || (out->cbSize != sizeof(SP_DRVINFO_DATA_V1_W) &&
               out->cbSize != sizeof(SP_DRVINFO_DATA_V2_W))) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  DRIVER_LIST *list = d ? &d->CompatDrivers : &s->ClassDrivers;
  if (d && list->Selected < 0) {
    list = &d->ClassDrivers;
  }

  if (list->Selected < 0 || (DWORD)list->Selected >= list->Count) {
    SetLastError(ERROR_NO_DRIVER_SELECTED);
    return FALSE;
  }

  fill_drvinfo_w(&list->Items[list->Selected], (DWORD)list->Selected, out);
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInstallParamsW(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  PVOID params
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = nullptr;
  if (device && !(d = device_of(s, device))) {
    return FALSE;
  }

  PSP_DEVINSTALL_PARAMS_W out = params;
  if (!out || out->cbSize != sizeof(SP_DEVINSTALL_PARAMS_W)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  SP_DEVINSTALL_PARAMS_W *src = d ? &d->InstallParams : &s->InstallParams;
  BOOL has = d ? d->HasInstallParams : s->HasInstallParams;
  if (has) {
    *out = *src;
  }
  else {
    memset(out, 0, sizeof(*out));
  }

  out->cbSize = sizeof(SP_DEVINSTALL_PARAMS_W);
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiSetDeviceInstallParamsW(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  PVOID params
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = nullptr;
  if (device && !(d = device_of(s, device))) {
    return FALSE;
  }

  PSP_DEVINSTALL_PARAMS_W in = params;
  if (!in || in->cbSize != sizeof(SP_DEVINSTALL_PARAMS_W)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  if (d) {
    d->InstallParams = *in;
    d->HasInstallParams = TRUE;
  }
  else {
    s->InstallParams = *in;
    s->HasInstallParams = TRUE;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiSetSelectedDevice(
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  if (!device) {
    s->SelectedDevice = ~0u;
    return TRUE;
  }

  DEVICE *d = device_of(s, device);
  if (!d) {
    return FALSE;
  }

  s->SelectedDevice = (DWORD)(d - s->Devices);
  return TRUE;
}

static BOOL class_params(HDEVINFO set, PSP_DEVINFO_DATA device, PVOID **params, DWORD **size)
{
    DEVICE_SET *s = set_of(set);
    if (!s)
        return FALSE;
    DEVICE *d = nullptr;
    if (device && !(d = device_of(s, device)))
        return FALSE;
    *params = d ? &d->ClassParams : &s->ClassParams;
    *size = d ? &d->ClassParamsSize : &s->ClassParamsSize;
    return TRUE;
}

static BOOL bad_header(PSP_CLASSINSTALL_HEADER header, DWORD size)
{
    if (header ? size < sizeof(*header) || header->cbSize != sizeof(*header) : size != 0) {
        SetLastError(ERROR_INVALID_USER_BUFFER);
        return TRUE;
    }
    return FALSE;
}

static BOOL di_copy_wide(
  PCWSTR text,
  PWSTR buf,
  DWORD size,
  PDWORD required
) {
  DWORD need = (DWORD)wcslen(text) + 1;
  if (required) {
    *required = need;
  }

  if (buf) {
    if (size < need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }

    memcpy(buf, text, need * sizeof(WCHAR));
  }
  else if (size == 0) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }

  return TRUE;
}

static BOOL di_copy_ansi(
  PCWSTR text,
  PSTR buf,
  DWORD size,
  PDWORD required
) {
  int need = WideCharToMultiByte(
    CP_ACP, 0, text, -1, nullptr, 0, nullptr, nullptr
  );
  if (required) {
    *required = (DWORD)need;
  }

  if (!buf || size < (DWORD)need) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }

  WideCharToMultiByte(CP_ACP, 0, text, -1, buf, (int)size, nullptr, nullptr);
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassDescriptionExW(
  const GUID *guid,
  PWSTR desc,
  DWORD size,
  PDWORD required,
  PCWSTR machine,
  PVOID reserved
) {
  if (!guid || reserved || (size && !desc)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (machine && *machine) {
    SetLastError(ERROR_INVALID_MACHINENAME);
    return FALSE;
  }

  WCHAR path[128];
  _snwprintf(
    path, RTL_NUMBER_OF(path),
    CLASS_KEY L"\\{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
    guid->Data1, guid->Data2, guid->Data3,
    guid->Data4[0], guid->Data4[1], guid->Data4[2], guid->Data4[3],
    guid->Data4[4], guid->Data4[5], guid->Data4[6], guid->Data4[7]
  );

  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_QUERY_VALUE, &key) !=
      ERROR_SUCCESS) {
    SetLastError(ERROR_INVALID_CLASS);
    return FALSE;
  }

  WCHAR text[256] = {0};
  DWORD bytes = sizeof(text) - sizeof(WCHAR);
  DWORD type = 0;
  LSTATUS st = RegQueryValueExW(
    key, nullptr, nullptr, &type, (BYTE *)text, &bytes
  );
  if (st != ERROR_SUCCESS || type != REG_SZ || !text[0]) {
    bytes = sizeof(text) - sizeof(WCHAR);
    st = RegQueryValueExW(key, L"Class", nullptr, &type, (BYTE *)text, &bytes);
  }
  RegCloseKey(key);

  if (st != ERROR_SUCCESS || type != REG_SZ) {
    SetLastError(ERROR_INVALID_CLASS);
    return FALSE;
  }

  return di_copy_wide(text, desc, size, required);
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassDescriptionW(
  const GUID *guid,
  PWSTR desc,
  DWORD size,
  PDWORD required
) {
  return SetupDiGetClassDescriptionExW(
    guid, desc, size, required, nullptr, nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassDescriptionExA(
  const GUID *guid,
  PSTR desc,
  DWORD size,
  PDWORD required,
  PCSTR machine,
  PVOID reserved
) {
  WCHAR wmach[MAX_PATH];
  if (machine && !MultiByteToWideChar(
        CP_ACP, 0, machine, -1, wmach, RTL_NUMBER_OF(wmach)
      )) {
    return FALSE;
  }

  WCHAR wide[256] = {0};
  DWORD wreq = 0;
  if (!SetupDiGetClassDescriptionExW(
        guid, wide, RTL_NUMBER_OF(wide), &wreq,
        machine ? wmach : nullptr, reserved
      )) {
    return FALSE;
  }

  return di_copy_ansi(wide, desc, size, required);
}

WINSETUPAPI BOOL WINAPI SetupDiBuildClassInfoListExW(
  DWORD flags,
  GUID *list,
  DWORD list_size,
  PDWORD required,
  PCWSTR machine,
  PVOID reserved
) {
  if (reserved || !required || (list_size && !list)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (machine && *machine) {
    SetLastError(ERROR_INVALID_MACHINENAME);
    return FALSE;
  }

  (void)flags;
  *required = 0;

  HKEY classes = nullptr;
  LSTATUS st = RegOpenKeyExW(
    HKEY_LOCAL_MACHINE, CLASS_KEY, 0, KEY_READ, &classes
  );
  if (st == ERROR_FILE_NOT_FOUND || st == ERROR_PATH_NOT_FOUND) {
    return TRUE;
  }

  if (st != ERROR_SUCCESS) {
    SetLastError((DWORD)st);
    return FALSE;
  }

  BOOL ok = TRUE;
  for (DWORD i = 0;; i++) {
    WCHAR name[64];
    DWORD chars = RTL_NUMBER_OF(name);
    st = RegEnumKeyExW(
      classes, i, name, &chars, nullptr, nullptr, nullptr, nullptr
    );
    if (st == ERROR_NO_MORE_ITEMS) {
      break;
    }

    if (st != ERROR_SUCCESS) {
      continue;
    }

    GUID g;
    if (!guid_from_key_name(name, &g)) {
      continue;
    }

    if (*required < list_size) {
      list[*required] = g;
    }
    else {
      ok = FALSE;
    }

    (*required)++;
  }

  RegCloseKey(classes);
  if (!ok) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiBuildClassInfoList(
  DWORD flags,
  GUID *list,
  DWORD list_size,
  PDWORD required
) {
  return SetupDiBuildClassInfoListExW(
    flags, list, list_size, required, nullptr, nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiBuildClassInfoListExA(
  DWORD flags,
  GUID *list,
  DWORD list_size,
  PDWORD required,
  PCSTR machine,
  PVOID reserved
) {
  WCHAR wmach[MAX_PATH];
  if (machine && !MultiByteToWideChar(
        CP_ACP, 0, machine, -1, wmach, RTL_NUMBER_OF(wmach)
      )) {
    return FALSE;
  }

  return SetupDiBuildClassInfoListExW(
    flags, list, list_size, required, machine ? wmach : nullptr, reserved
  );
}

WINSETUPAPI HKEY WINAPI SetupDiOpenClassRegKeyExA(
  const GUID *guid,
  REGSAM access,
  DWORD flags,
  PCSTR machine,
  PVOID reserved
) {
  WCHAR wmach[MAX_PATH];
  if (machine && !MultiByteToWideChar(
        CP_ACP, 0, machine, -1, wmach, RTL_NUMBER_OF(wmach)
      )) {
    return INVALID_HANDLE_VALUE;
  }

  return SetupDiOpenClassRegKeyExW(
    guid, access, flags, machine ? wmach : nullptr, reserved
  );
}

WINSETUPAPI BOOL WINAPI SetupDiGetINFClassW(
  PCWSTR inf_name,
  GUID *class_guid,
  PWSTR class_name,
  DWORD class_name_size,
  PDWORD required_size
) {
  if (!inf_name || !*inf_name || !class_guid || !class_name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  HINF inf = SetupOpenInfFileW(inf_name, nullptr, INF_STYLE_WIN4, nullptr);
  if (inf == INVALID_HANDLE_VALUE) {
    return FALSE;
  }

  WCHAR name_buf[64] = {0};
  WCHAR guid_buf[64] = {0};
  INFCONTEXT ctx;
  BOOL has_name = SetupFindFirstLineW(inf, L"Version", L"Class", &ctx) &&
                  SetupGetStringFieldW(
                    &ctx, 1, name_buf, RTL_NUMBER_OF(name_buf), nullptr
                  );
  BOOL has_guid = SetupFindFirstLineW(inf, L"Version", L"ClassGUID", &ctx) &&
                  SetupGetStringFieldW(
                    &ctx, 1, guid_buf, RTL_NUMBER_OF(guid_buf), nullptr
                  );
  SetupCloseInfFile(inf);

  memset(class_guid, 0, sizeof(*class_guid));
  if (has_guid) {
    parse_guid(guid_buf, class_guid);
  }
  else if (has_name) {
    DWORD req = 0;
    SetupDiClassGuidsFromNameW(name_buf, class_guid, 1, &req);
  }

  if (!has_name && has_guid) {
    SetupDiClassNameFromGuidW(
      class_guid, name_buf, RTL_NUMBER_OF(name_buf), nullptr
    );
  }

  return di_copy_wide(name_buf, class_name, class_name_size, required_size);
}

WINSETUPAPI BOOL WINAPI SetupDiGetINFClassA(
  PCSTR inf_name,
  GUID *class_guid,
  PSTR class_name,
  DWORD class_name_size,
  PDWORD required_size
) {
  if (!inf_name || !class_guid || !class_name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WCHAR inf_w[MAX_PATH];
  if (!MultiByteToWideChar(
        CP_ACP, 0, inf_name, -1, inf_w, RTL_NUMBER_OF(inf_w)
      )) {
    return FALSE;
  }

  WCHAR name_w[64] = {0};
  if (!SetupDiGetINFClassW(
        inf_w, class_guid, name_w, RTL_NUMBER_OF(name_w), nullptr
      )) {
    return FALSE;
  }

  return di_copy_ansi(name_w, class_name, class_name_size, required_size);
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInfoListClass(
  HDEVINFO set,
  GUID *class_guid
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  if (!class_guid) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (!s->HasClass) {
    SetLastError(ERROR_NO_ASSOCIATED_CLASS);
    return FALSE;
  }

  *class_guid = s->Class;
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInfoListDetailW(
  HDEVINFO set,
  SP_DEVINFO_LIST_DETAIL_DATA_W_EX *detail
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  if (!detail || detail->cbSize != sizeof(*detail)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  detail->ClassGuid = s->HasClass ? s->Class : (GUID){0};
  detail->RemoteMachineHandle = nullptr;
  detail->RemoteMachineName[0] = 0;
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInfoListDetailA(
  HDEVINFO set,
  SP_DEVINFO_LIST_DETAIL_DATA_A_EX *detail
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  if (!detail || detail->cbSize != sizeof(*detail)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  detail->ClassGuid = s->HasClass ? s->Class : (GUID){0};
  detail->RemoteMachineHandle = nullptr;
  detail->RemoteMachineName[0] = 0;
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiDeleteDeviceInfo(
  HDEVINFO set,
  PSP_DEVINFO_DATA devinfo_data
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, devinfo_data);
  if (!d) {
    return FALSE;
  }

  DWORD idx = (DWORD)(d - s->Devices);
  HeapFree(GetProcessHeap(), 0, d->ClassParams);
  clear_driver_list(&d->ClassDrivers);
  clear_driver_list(&d->CompatDrivers);

  for (DWORD i = idx + 1; i < s->DeviceCount; i++) {
    s->Devices[i - 1] = s->Devices[i];
  }

  s->DeviceCount--;
  if (s->SelectedDevice == idx + 1) {
    s->SelectedDevice = 0;
  }
  else if (s->SelectedDevice > idx + 1) {
    s->SelectedDevice--;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiRegisterDeviceInfo(
  HDEVINFO set,
  PSP_DEVINFO_DATA devinfo_data,
  DWORD flags,
  PVOID compare_proc,
  PVOID compare_context,
  PSP_DEVINFO_DATA dup_device
) {
  (void)flags;
  (void)compare_proc;
  (void)compare_context;
  (void)dup_device;

  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, devinfo_data);
  if (!d) {
    return FALSE;
  }

  if (!d->Inst) {
    DEVINST root = 0;
    CM_Locate_DevNodeW(&root, nullptr, CM_LOCATE_DEVNODE_NORMAL);
    CM_Create_DevNodeW(&d->Inst, d->Id, root, 2);
    if (d->Inst) {
      devinfo_data->DevInst = d->Inst;
    }
  }

  return TRUE;
}

WINSETUPAPI HKEY WINAPI SetupDiCreateDevRegKeyA(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  DWORD scope,
  DWORD profile,
  DWORD key_type,
  HINF inf,
  PCSTR inf_section
) {
  WCHAR sec_w[256];
  if (inf_section && !MultiByteToWideChar(
        CP_ACP, 0, inf_section, -1, sec_w, RTL_NUMBER_OF(sec_w)
      )) {
    return INVALID_HANDLE_VALUE;
  }

  return SetupDiCreateDevRegKeyW(
    set, device, scope, profile, key_type, inf,
    inf_section ? sec_w : nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiDeleteDevRegKey(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  DWORD scope,
  DWORD profile,
  DWORD key_type
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, device);
  if (!d) {
    return FALSE;
  }

  ULONG cm_flags = 0;
  if (scope == DICS_FLAG_CONFIGSPECIFIC) {
    cm_flags |= CM_REGISTRY_CONFIG;
  }

  if (key_type == DIREG_DRV) {
    cm_flags |= CM_REGISTRY_SOFTWARE;
  }

  return cr_result(
    CM_Delete_DevNode_Key(d->Inst, profile, cm_flags),
    ERROR_FILE_NOT_FOUND
  );
}

WINSETUPAPI BOOL WINAPI SetupDiCreateDeviceInterfaceW(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  const GUID *iface_class,
  PCWSTR ref_str,
  DWORD flags,
  PSP_DEVICE_INTERFACE_DATA iface_data
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, device);
  if (!d) {
    return FALSE;
  }

  if (!iface_class || flags) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (iface_data && iface_data->cbSize != sizeof(*iface_data)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  WCHAR link[MAX_PATH_CHARS];
  ULONG len = RTL_NUMBER_OF(link);
  GUID cls = *iface_class;
  CONFIGRET cr = CM_Register_Device_InterfaceW(
    d->Inst, &cls, ref_str, link, &len, 0
  );
  if (cr != CR_SUCCESS) {
    return cr_result(cr, ERROR_INVALID_DATA);
  }

  if (!grow((void **)&s->Ifaces, &s->IfaceCapacity,
            s->IfaceCount, sizeof(IFACE))) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  DWORD idx = s->IfaceCount++;
  IFACE *f = &s->Ifaces[idx];
  lstrcpynW(f->Path, link, MAX_PATH_CHARS);
  f->Class = *iface_class;
  f->Device = (DWORD)(d - s->Devices);

  if (iface_data) {
    iface_data->InterfaceClassGuid = f->Class;
    iface_data->Flags = 0;
    iface_data->Reserved = idx + 1;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiCreateDeviceInterfaceA(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  const GUID *iface_class,
  PCSTR ref_str,
  DWORD flags,
  PSP_DEVICE_INTERFACE_DATA iface_data
) {
  WCHAR ref_w[256];
  if (ref_str && !MultiByteToWideChar(
        CP_ACP, 0, ref_str, -1, ref_w, RTL_NUMBER_OF(ref_w)
      )) {
    return FALSE;
  }

  return SetupDiCreateDeviceInterfaceW(
    set, device, iface_class, ref_str ? ref_w : nullptr, flags, iface_data
  );
}

WINSETUPAPI HKEY WINAPI SetupDiCreateDeviceInterfaceRegKeyA(
  HDEVINFO set,
  PSP_DEVICE_INTERFACE_DATA iface,
  DWORD reserved,
  REGSAM access,
  HINF inf,
  PCSTR inf_section
) {
  WCHAR sec_w[256];
  if (inf_section && !MultiByteToWideChar(
        CP_ACP, 0, inf_section, -1, sec_w, RTL_NUMBER_OF(sec_w)
      )) {
    return INVALID_HANDLE_VALUE;
  }

  return SetupDiCreateDeviceInterfaceRegKeyW(
    set, iface, reserved, access, inf, inf_section ? sec_w : nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiDeleteDeviceInterfaceRegKey(
  HDEVINFO set,
  PSP_DEVICE_INTERFACE_DATA iface,
  DWORD reserved
) {
  if (reserved) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  IFACE *f = iface_of(s, iface);
  if (!f) {
    return FALSE;
  }

  return cr_result(
    CM_Delete_Device_Interface_KeyW(f->Path, 0), ERROR_FILE_NOT_FOUND
  );
}

WINSETUPAPI BOOL WINAPI SetupDiDeleteDeviceInterfaceData(
  HDEVINFO set,
  PSP_DEVICE_INTERFACE_DATA iface
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  IFACE *f = iface_of(s, iface);
  if (!f) {
    return FALSE;
  }

  DWORD idx = (DWORD)(f - s->Ifaces);
  for (DWORD i = idx + 1; i < s->IfaceCount; i++) {
    s->Ifaces[i - 1] = s->Ifaces[i];
  }

  s->IfaceCount--;
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiRemoveDeviceInterface(
  HDEVINFO set,
  PSP_DEVICE_INTERFACE_DATA iface
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  IFACE *f = iface_of(s, iface);
  if (!f) {
    return FALSE;
  }

  CONFIGRET cr = CM_Unregister_Device_InterfaceW(f->Path, 0);
  if (cr != CR_SUCCESS && cr != CR_NO_SUCH_DEVICE_INTERFACE) {
    return cr_result(cr, ERROR_NO_SUCH_DEVICE_INTERFACE);
  }

  return SetupDiDeleteDeviceInterfaceData(set, iface);
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInterfaceAlias(
  HDEVINFO set,
  PSP_DEVICE_INTERFACE_DATA iface,
  const GUID *alias_class,
  PSP_DEVICE_INTERFACE_DATA alias_data
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  IFACE *f = iface_of(s, iface);
  if (!f) {
    return FALSE;
  }

  if (!alias_class || !alias_data ||
      alias_data->cbSize != sizeof(*alias_data)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WCHAR alias_path[MAX_PATH_CHARS];
  ULONG len = RTL_NUMBER_OF(alias_path);
  GUID cls = *alias_class;
  CONFIGRET cr = CM_Get_Device_Interface_AliasW(
    f->Path, &cls, alias_path, &len, 0
  );
  if (cr != CR_SUCCESS) {
    return cr_result(cr, ERROR_NO_SUCH_DEVICE_INTERFACE);
  }

  return SetupDiOpenDeviceInterfaceW(set, alias_path, 0, alias_data);
}

WINSETUPAPI BOOL WINAPI SetupDiSetDeviceInterfaceDefault(
  HDEVINFO set,
  PSP_DEVICE_INTERFACE_DATA iface,
  DWORD flags,
  PVOID reserved
) {
  if (flags || reserved) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  IFACE *f = iface_of(s, iface);
  if (!f) {
    return FALSE;
  }

  iface->Flags |= SPINT_DEFAULT;
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiSetDevicePropertyW(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  const DEVPROPKEY *key,
  DEVPROPTYPE type,
  const BYTE *buffer,
  DWORD size,
  DWORD flags
) {
  if (flags) {
    SetLastError(ERROR_INVALID_FLAGS);
    return FALSE;
  }

  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, device);
  if (!d) {
    return FALSE;
  }

  return cr_result(
    CM_Set_DevNode_PropertyW(d->Inst, key, type, (PBYTE)buffer, size, 0),
    ERROR_INVALID_DATA
  );
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInterfacePropertyKeys(
  HDEVINFO set,
  PSP_DEVICE_INTERFACE_DATA iface,
  DEVPROPKEY *keys,
  DWORD max_count,
  PDWORD required_count,
  DWORD flags
) {
  if (flags) {
    SetLastError(ERROR_INVALID_FLAGS);
    return FALSE;
  }

  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  IFACE *f = iface_of(s, iface);
  if (!f) {
    return FALSE;
  }

  ULONG count = max_count;
  CONFIGRET cr = CM_Get_Device_Interface_Property_KeysW(
    f->Path, keys, &count, 0
  );
  if (required_count) {
    *required_count = count;
  }

  return cr_result(cr, ERROR_NOT_FOUND);
}

WINSETUPAPI BOOL WINAPI SetupDiSetDeviceInterfacePropertyW(
  HDEVINFO set,
  PSP_DEVICE_INTERFACE_DATA iface,
  const DEVPROPKEY *key,
  DEVPROPTYPE type,
  const BYTE *buffer,
  DWORD size,
  DWORD flags
) {
  if (flags) {
    SetLastError(ERROR_INVALID_FLAGS);
    return FALSE;
  }

  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  IFACE *f = iface_of(s, iface);
  if (!f) {
    return FALSE;
  }

  return cr_result(
    CM_Set_Device_Interface_PropertyW(
      f->Path, key, type, (PBYTE)buffer, size, 0
    ),
    ERROR_INVALID_DATA
  );
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassPropertyExW(
  const GUID *guid,
  const DEVPROPKEY *key,
  DEVPROPTYPE *type,
  PBYTE buffer,
  DWORD size,
  PDWORD required,
  DWORD flags,
  PCWSTR machine,
  PVOID reserved
) {
  if (reserved) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (machine && *machine) {
    SetLastError(ERROR_INVALID_MACHINENAME);
    return FALSE;
  }

  ULONG len = size;
  ULONG cm_flags = (flags & 2u) ? 1u : 0u;
  CONFIGRET cr = CM_Get_Class_PropertyW(
    guid, key, type, buffer, &len, cm_flags
  );
  if (required) {
    *required = len;
  }

  return cr_result(cr, ERROR_NOT_FOUND);
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassPropertyW(
  const GUID *guid,
  const DEVPROPKEY *key,
  DEVPROPTYPE *type,
  PBYTE buffer,
  DWORD size,
  PDWORD required,
  DWORD flags
) {
  return SetupDiGetClassPropertyExW(
    guid, key, type, buffer, size, required, flags, nullptr, nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiSetClassPropertyExW(
  const GUID *guid,
  const DEVPROPKEY *key,
  DEVPROPTYPE type,
  const BYTE *buffer,
  DWORD size,
  DWORD flags,
  PCWSTR machine,
  PVOID reserved
) {
  if (reserved) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (machine && *machine) {
    SetLastError(ERROR_INVALID_MACHINENAME);
    return FALSE;
  }

  ULONG cm_flags = (flags & 2u) ? 1u : 0u;
  return cr_result(
    CM_Set_Class_PropertyW(guid, key, type, (PBYTE)buffer, size, cm_flags),
    ERROR_INVALID_DATA
  );
}

WINSETUPAPI BOOL WINAPI SetupDiSetClassPropertyW(
  const GUID *guid,
  const DEVPROPKEY *key,
  DEVPROPTYPE type,
  const BYTE *buffer,
  DWORD size,
  DWORD flags
) {
  return SetupDiSetClassPropertyExW(
    guid, key, type, buffer, size, flags, nullptr, nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassPropertyKeysExW(
  const GUID *guid,
  DEVPROPKEY *keys,
  DWORD max_count,
  PDWORD required_count,
  DWORD flags,
  PCWSTR machine,
  PVOID reserved
) {
  if (reserved) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (machine && *machine) {
    SetLastError(ERROR_INVALID_MACHINENAME);
    return FALSE;
  }

  ULONG count = max_count;
  ULONG cm_flags = (flags & 2u) ? 1u : 0u;
  CONFIGRET cr = CM_Get_Class_Property_Keys(guid, keys, &count, cm_flags);
  if (required_count) {
    *required_count = count;
  }

  return cr_result(cr, ERROR_NOT_FOUND);
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassPropertyKeys(
  const GUID *guid,
  DEVPROPKEY *keys,
  DWORD max_count,
  PDWORD required_count,
  DWORD flags
) {
  return SetupDiGetClassPropertyKeysExW(
    guid, keys, max_count, required_count, flags, nullptr, nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassRegistryPropertyW(
  const GUID *guid,
  DWORD property,
  PDWORD reg_type,
  PBYTE buffer,
  DWORD size,
  PDWORD required,
  PCWSTR machine,
  PVOID reserved
) {
  if (reserved) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (machine && *machine) {
    SetLastError(ERROR_INVALID_MACHINENAME);
    return FALSE;
  }

  ULONG len = size;
  ULONG kind = 0;
  CONFIGRET cr = CM_Get_Class_Registry_PropertyW(
    guid, property + 1, &kind, buffer, &len, 0, nullptr
  );
  if (reg_type) {
    *reg_type = kind;
  }

  if (required) {
    *required = len;
  }

  return cr_result(cr, ERROR_INVALID_DATA);
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassRegistryPropertyA(
  const GUID *guid,
  DWORD property,
  PDWORD reg_type,
  PBYTE buffer,
  DWORD size,
  PDWORD required,
  PCSTR machine,
  PVOID reserved
) {
  WCHAR wmach[MAX_PATH];
  if (machine && !MultiByteToWideChar(
        CP_ACP, 0, machine, -1, wmach, RTL_NUMBER_OF(wmach)
      )) {
    return FALSE;
  }

  BYTE wide[512];
  DWORD wreq = 0;
  DWORD kind = 0;
  BOOL ok = SetupDiGetClassRegistryPropertyW(
    guid, property, &kind, wide, sizeof(wide), &wreq,
    machine ? wmach : nullptr, reserved
  );
  if (!ok && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
    return FALSE;
  }

  PBYTE src = wide;
  if (!ok) {
    src = HeapAlloc(GetProcessHeap(), 0, wreq);
    if (!src) {
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
    }

    if (!SetupDiGetClassRegistryPropertyW(
          guid, property, &kind, src, wreq, &wreq,
          machine ? wmach : nullptr, reserved
        )) {
      HeapFree(GetProcessHeap(), 0, src);
      return FALSE;
    }
  }

  if (reg_type) {
    *reg_type = kind;
  }

  BOOL res = TRUE;
  if (kind == REG_SZ || kind == REG_EXPAND_SZ || kind == REG_MULTI_SZ) {
    int wchars = (int)(wreq / sizeof(WCHAR));
    int need = WideCharToMultiByte(
      CP_ACP, 0, (PCWSTR)src, wchars, nullptr, 0, nullptr, nullptr
    );
    if (required) {
      *required = (DWORD)need;
    }

    if (!buffer || size < (DWORD)need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      res = FALSE;
    }
    else {
      WideCharToMultiByte(
        CP_ACP, 0, (PCWSTR)src, wchars, (PSTR)buffer, (int)size,
        nullptr, nullptr
      );
    }
  }
  else {
    if (required) {
      *required = wreq;
    }

    if (!buffer || size < wreq) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      res = FALSE;
    }
    else if (wreq) {
      memcpy(buffer, src, wreq);
    }
  }

  if (src != wide) {
    HeapFree(GetProcessHeap(), 0, src);
  }

  return res;
}

WINSETUPAPI BOOL WINAPI SetupDiSetClassRegistryPropertyW(
  const GUID *guid,
  DWORD property,
  const BYTE *buffer,
  DWORD size,
  PCWSTR machine,
  PVOID reserved
) {
  if (reserved) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (machine && *machine) {
    SetLastError(ERROR_INVALID_MACHINENAME);
    return FALSE;
  }

  return cr_result(
    CM_Set_Class_Registry_PropertyW(
      guid, property + 1, (PVOID)buffer, size, 0, nullptr
    ),
    ERROR_INVALID_DATA
  );
}

WINSETUPAPI BOOL WINAPI SetupDiSetClassRegistryPropertyA(
  const GUID *guid,
  DWORD property,
  const BYTE *buffer,
  DWORD size,
  PCSTR machine,
  PVOID reserved
) {
  WCHAR wmach[MAX_PATH];
  if (machine && !MultiByteToWideChar(
        CP_ACP, 0, machine, -1, wmach, RTL_NUMBER_OF(wmach)
      )) {
    return FALSE;
  }

  return SetupDiSetClassRegistryPropertyW(
    guid, property, buffer, size, machine ? wmach : nullptr, reserved
  );
}

WINSETUPAPI BOOL WINAPI SetupDiGetCustomDevicePropertyW(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  PCWSTR custom_prop,
  DWORD flags,
  PDWORD reg_type,
  PBYTE buffer,
  DWORD size,
  PDWORD required
) {
  (void)flags;
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, device);
  if (!d || !custom_prop) {
    if (d) {
      SetLastError(ERROR_INVALID_PARAMETER);
    }

    return FALSE;
  }

  HKEY hw = device_key(d, DIREG_DEV, KEY_QUERY_VALUE, FALSE);
  if (!hw) {
    SetLastError(ERROR_INVALID_DATA);
    return FALSE;
  }

  DWORD kind = 0;
  DWORD len = buffer ? size : 0;
  LSTATUS st = RegQueryValueExW(
    hw, custom_prop, nullptr, &kind, buffer, &len
  );
  RegCloseKey(hw);

  if (reg_type) {
    *reg_type = kind;
  }

  if (required) {
    *required = len;
  }

  if (st == ERROR_MORE_DATA || (!buffer && st == ERROR_SUCCESS)) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }

  if (st != ERROR_SUCCESS) {
    SetLastError(ERROR_INVALID_DATA);
    return FALSE;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetCustomDevicePropertyA(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  PCSTR custom_prop,
  DWORD flags,
  PDWORD reg_type,
  PBYTE buffer,
  DWORD size,
  PDWORD required
) {
  if (!custom_prop) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WCHAR prop_w[256];
  if (!MultiByteToWideChar(
        CP_ACP, 0, custom_prop, -1, prop_w, RTL_NUMBER_OF(prop_w)
      )) {
    return FALSE;
  }

  BYTE wide[512];
  DWORD wreq = 0;
  DWORD kind = 0;
  BOOL ok = SetupDiGetCustomDevicePropertyW(
    set, device, prop_w, flags, &kind, wide, sizeof(wide), &wreq
  );
  if (!ok && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
    return FALSE;
  }

  PBYTE src = wide;
  if (!ok) {
    src = HeapAlloc(GetProcessHeap(), 0, wreq);
    if (!src) {
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
    }

    if (!SetupDiGetCustomDevicePropertyW(
          set, device, prop_w, flags, &kind, src, wreq, &wreq
        )) {
      HeapFree(GetProcessHeap(), 0, src);
      return FALSE;
    }
  }

  if (reg_type) {
    *reg_type = kind;
  }

  BOOL res = TRUE;
  if (kind == REG_SZ || kind == REG_EXPAND_SZ || kind == REG_MULTI_SZ) {
    int wchars = (int)(wreq / sizeof(WCHAR));
    int need = WideCharToMultiByte(
      CP_ACP, 0, (PCWSTR)src, wchars, nullptr, 0, nullptr, nullptr
    );
    if (required) {
      *required = (DWORD)need;
    }

    if (!buffer || size < (DWORD)need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      res = FALSE;
    }
    else {
      WideCharToMultiByte(
        CP_ACP, 0, (PCWSTR)src, wchars, (PSTR)buffer, (int)size,
        nullptr, nullptr
      );
    }
  }
  else {
    if (required) {
      *required = wreq;
    }

    if (!buffer || size < wreq) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      res = FALSE;
    }
    else if (wreq) {
      memcpy(buffer, src, wreq);
    }
  }

  if (src != wide) {
    HeapFree(GetProcessHeap(), 0, src);
  }

  return res;
}

WINSETUPAPI BOOL WINAPI SetupDiGetSelectedDevice(
  HDEVINFO set,
  PSP_DEVINFO_DATA devinfo_data
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  if (!devinfo_data || devinfo_data->cbSize != sizeof(*devinfo_data)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  if (!s->SelectedDevice || s->SelectedDevice > s->DeviceCount) {
    SetLastError(ERROR_NO_DEVICE_SELECTED);
    return FALSE;
  }

  return fill_devinfo(s, s->SelectedDevice - 1, devinfo_data);
}

WINSETUPAPI BOOL WINAPI SetupDiGetDeviceInstallParamsA(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  SP_DEVINSTALL_PARAMS_A_EX *params
) {
  if (!params || params->cbSize != sizeof(*params)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  SP_DEVINSTALL_PARAMS_W wide = {0};
  wide.cbSize = sizeof(wide);
  if (!SetupDiGetDeviceInstallParamsW(set, device, &wide)) {
    return FALSE;
  }

  params->Flags = wide.Flags;
  params->FlagsEx = wide.FlagsEx;
  params->hwndParent = wide.hwndParent;
  params->InstallMsgHandler = (PSP_FILE_CALLBACK_A)wide.InstallMsgHandler;
  params->InstallMsgHandlerContext = wide.InstallMsgHandlerContext;
  params->FileQueue = wide.FileQueue;
  params->ClassInstallReserved = wide.ClassInstallReserved;
  params->Reserved = wide.Reserved;
  WideCharToMultiByte(
    CP_ACP, 0, wide.DriverPath, -1, params->DriverPath, MAX_PATH,
    nullptr, nullptr
  );
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiSetDeviceInstallParamsA(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  SP_DEVINSTALL_PARAMS_A_EX *params
) {
  if (!params || params->cbSize != sizeof(*params)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  SP_DEVINSTALL_PARAMS_W wide = {0};
  wide.cbSize = sizeof(wide);
  wide.Flags = params->Flags;
  wide.FlagsEx = params->FlagsEx;
  wide.hwndParent = params->hwndParent;
  wide.InstallMsgHandler = (PSP_FILE_CALLBACK_W)params->InstallMsgHandler;
  wide.InstallMsgHandlerContext = params->InstallMsgHandlerContext;
  wide.FileQueue = params->FileQueue;
  wide.ClassInstallReserved = params->ClassInstallReserved;
  wide.Reserved = params->Reserved;
  MultiByteToWideChar(
    CP_ACP, 0, params->DriverPath, -1, wide.DriverPath, MAX_PATH
  );
  return SetupDiSetDeviceInstallParamsW(set, device, &wide);
}

WINSETUPAPI BOOL WINAPI SetupDiGetSelectedDriverA(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  SP_DRVINFO_DATA_V2_A_EX *driver
) {
  if (!driver ||
      (driver->cbSize != sizeof(SP_DRVINFO_DATA_V1_A_EX) &&
       driver->cbSize != sizeof(SP_DRVINFO_DATA_V2_A_EX))) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  SP_DRVINFO_DATA_V2_W wide = {0};
  wide.cbSize = sizeof(wide);
  if (!SetupDiGetSelectedDriverW(set, device, &wide)) {
    return FALSE;
  }

  driver->DriverType = wide.DriverType;
  driver->Reserved = wide.Reserved;
  WideCharToMultiByte(
    CP_ACP, 0, wide.Description, -1, driver->Description, LINE_LEN,
    nullptr, nullptr
  );
  WideCharToMultiByte(
    CP_ACP, 0, wide.MfgName, -1, driver->MfgName, LINE_LEN,
    nullptr, nullptr
  );
  WideCharToMultiByte(
    CP_ACP, 0, wide.ProviderName, -1, driver->ProviderName, LINE_LEN,
    nullptr, nullptr
  );
  if (driver->cbSize == sizeof(SP_DRVINFO_DATA_V2_A_EX)) {
    driver->DriverDate = wide.DriverDate;
    driver->DriverVersion = wide.DriverVersion;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiSetSelectedDriverW(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  PSP_DRVINFO_DATA_V2_W driver
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = nullptr;
  if (device && !(d = device_of(s, device))) {
    return FALSE;
  }

  if (!driver) {
    if (d) {
      d->ClassDrivers.Selected = -1;
      d->CompatDrivers.Selected = -1;
    }
    else {
      s->ClassDrivers.Selected = -1;
    }

    return TRUE;
  }

  if (driver->cbSize != sizeof(SP_DRVINFO_DATA_V1_W) &&
      driver->cbSize != sizeof(SP_DRVINFO_DATA_V2_W)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  DRIVER_LIST *list = driver_list_of(s, d, driver->DriverType);
  if (!list) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  for (DWORD i = 0; i < list->Count; i++) {
    if ((ULONG_PTR)&list->Items[i] == driver->Reserved ||
        (!_wcsicmp(list->Items[i].Description, driver->Description) &&
         !_wcsicmp(list->Items[i].MfgName, driver->MfgName))) {
      list->Selected = (LONG)i;
      return TRUE;
    }
  }

  SetLastError(ERROR_INVALID_PARAMETER);
  return FALSE;
}

WINSETUPAPI BOOL WINAPI SetupDiSetSelectedDriverA(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  SP_DRVINFO_DATA_V2_A_EX *driver
) {
  if (!driver) {
    return SetupDiSetSelectedDriverW(set, device, nullptr);
  }

  if (driver->cbSize != sizeof(SP_DRVINFO_DATA_V1_A_EX) &&
      driver->cbSize != sizeof(SP_DRVINFO_DATA_V2_A_EX)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  SP_DRVINFO_DATA_V2_W wide = {0};
  wide.cbSize = sizeof(wide);
  wide.DriverType = driver->DriverType;
  wide.Reserved = driver->Reserved;
  MultiByteToWideChar(
    CP_ACP, 0, driver->Description, -1, wide.Description, LINE_LEN
  );
  MultiByteToWideChar(
    CP_ACP, 0, driver->MfgName, -1, wide.MfgName, LINE_LEN
  );
  MultiByteToWideChar(
    CP_ACP, 0, driver->ProviderName, -1, wide.ProviderName, LINE_LEN
  );
  return SetupDiSetSelectedDriverW(set, device, &wide);
}

WINSETUPAPI BOOL WINAPI SetupDiGetDriverInfoDetailA(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  SP_DRVINFO_DATA_V2_A_EX *driver,
  SP_DRVINFO_DETAIL_DATA_A_EX *detail,
  DWORD detail_size,
  PDWORD required_size
) {
  if (!driver ||
      (driver->cbSize != sizeof(SP_DRVINFO_DATA_V1_A_EX) &&
       driver->cbSize != sizeof(SP_DRVINFO_DATA_V2_A_EX))) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  SP_DRVINFO_DATA_V2_W wdrv = {0};
  wdrv.cbSize = sizeof(wdrv);
  wdrv.DriverType = driver->DriverType;
  wdrv.Reserved = driver->Reserved;
  MultiByteToWideChar(
    CP_ACP, 0, driver->Description, -1, wdrv.Description, LINE_LEN
  );
  MultiByteToWideChar(
    CP_ACP, 0, driver->MfgName, -1, wdrv.MfgName, LINE_LEN
  );
  MultiByteToWideChar(
    CP_ACP, 0, driver->ProviderName, -1, wdrv.ProviderName, LINE_LEN
  );

  BYTE wbuf[sizeof(SP_DRVINFO_DETAIL_DATA_W) + 512];
  SP_DRVINFO_DETAIL_DATA_W *wdet = (SP_DRVINFO_DETAIL_DATA_W *)wbuf;
  memset(wbuf, 0, sizeof(wbuf));
  wdet->cbSize = sizeof(SP_DRVINFO_DETAIL_DATA_W);

  DWORD wreq = 0;
  if (!SetupDiGetDriverInfoDetailW(
        set, device, &wdrv, wdet, sizeof(wbuf), &wreq
      )) {
    return FALSE;
  }

  int hwid_bytes = WideCharToMultiByte(
    CP_ACP, 0, wdet->HardwareID, -1, nullptr, 0, nullptr, nullptr
  );
  DWORD need = (DWORD)offsetof(SP_DRVINFO_DETAIL_DATA_A_EX, HardwareID) +
               (DWORD)(hwid_bytes > 0 ? hwid_bytes : 1) + 1;
  if (required_size) {
    *required_size = need;
  }

  if (detail) {
    if (detail->cbSize != sizeof(SP_DRVINFO_DETAIL_DATA_A_EX)) {
      SetLastError(ERROR_INVALID_USER_BUFFER);
      return FALSE;
    }

    detail->InfDate = wdet->InfDate;
    detail->CompatIDsOffset = 0;
    detail->CompatIDsLength = 0;
    detail->Reserved = wdet->Reserved;
    WideCharToMultiByte(
      CP_ACP, 0, wdet->SectionName, -1, detail->SectionName, LINE_LEN,
      nullptr, nullptr
    );
    WideCharToMultiByte(
      CP_ACP, 0, wdet->InfFileName, -1, detail->InfFileName, MAX_PATH,
      nullptr, nullptr
    );
    WideCharToMultiByte(
      CP_ACP, 0, wdet->DrvDescription, -1, detail->DrvDescription, LINE_LEN,
      nullptr, nullptr
    );

    if (detail_size < need) {
      detail->HardwareID[0] = 0;
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }

    WideCharToMultiByte(
      CP_ACP, 0, wdet->HardwareID, -1, detail->HardwareID, hwid_bytes,
      nullptr, nullptr
    );
    detail->HardwareID[hwid_bytes] = 0;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiSetDriverInstallParamsW(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  PSP_DRVINFO_DATA_V2_W driver,
  SP_DRVINSTALL_PARAMS_EX *params
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  if (device && !device_of(s, device)) {
    return FALSE;
  }

  if (!driver || !params || params->cbSize != sizeof(*params)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiSetDriverInstallParamsA(
  HDEVINFO set,
  PSP_DEVINFO_DATA device,
  SP_DRVINFO_DATA_V2_A_EX *driver,
  SP_DRVINSTALL_PARAMS_EX *params
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  if (device && !device_of(s, device)) {
    return FALSE;
  }

  if (!driver || !params || params->cbSize != sizeof(*params)) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiCancelDriverInfoSearch(HDEVINFO set)
{
  return set_of(set) != nullptr;
}

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileListExW(
  PDWORD list,
  DWORD list_size,
  PDWORD required,
  PDWORD current_index,
  PCWSTR machine,
  PVOID reserved
) {
  if (reserved || !required || (list_size && !list)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (machine && *machine) {
    SetLastError(ERROR_INVALID_MACHINENAME);
    return FALSE;
  }

  *required = 1;
  if (current_index) {
    *current_index = 0;
  }

  if (list_size < 1) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }

  list[0] = 1;
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileList(
  PDWORD list,
  DWORD list_size,
  PDWORD required,
  PDWORD current_index
) {
  return SetupDiGetHwProfileListExW(
    list, list_size, required, current_index, nullptr, nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileListExA(
  PDWORD list,
  DWORD list_size,
  PDWORD required,
  PDWORD current_index,
  PCSTR machine,
  PVOID reserved
) {
  WCHAR wmach[MAX_PATH];
  if (machine && !MultiByteToWideChar(
        CP_ACP, 0, machine, -1, wmach, RTL_NUMBER_OF(wmach)
      )) {
    return FALSE;
  }

  return SetupDiGetHwProfileListExW(
    list, list_size, required, current_index,
    machine ? wmach : nullptr, reserved
  );
}

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileFriendlyNameExW(
  DWORD profile,
  PWSTR name,
  DWORD size,
  PDWORD required,
  PCWSTR machine,
  PVOID reserved
) {
  if (reserved || (size && !name)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (machine && *machine) {
    SetLastError(ERROR_INVALID_MACHINENAME);
    return FALSE;
  }

  if (profile != 0 && profile != 1) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WCHAR text[80] = L"Profile 1";
  DWORD bytes = sizeof(text) - sizeof(WCHAR);
  RegGetValueW(
    HKEY_LOCAL_MACHINE,
    L"SYSTEM\\CurrentControlSet\\Control\\IDConfigDB\\"
    L"Hardware Profiles\\0001",
    L"FriendlyName", RRF_RT_REG_SZ, nullptr, text, &bytes
  );

  return di_copy_wide(text, name, size, required);
}

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileFriendlyNameW(
  DWORD profile,
  PWSTR name,
  DWORD size,
  PDWORD required
) {
  return SetupDiGetHwProfileFriendlyNameExW(
    profile, name, size, required, nullptr, nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileFriendlyNameExA(
  DWORD profile,
  PSTR name,
  DWORD size,
  PDWORD required,
  PCSTR machine,
  PVOID reserved
) {
  WCHAR wmach[MAX_PATH];
  if (machine && !MultiByteToWideChar(
        CP_ACP, 0, machine, -1, wmach, RTL_NUMBER_OF(wmach)
      )) {
    return FALSE;
  }

  WCHAR wide[80] = {0};
  DWORD wreq = 0;
  if (!SetupDiGetHwProfileFriendlyNameExW(
        profile, wide, RTL_NUMBER_OF(wide), &wreq,
        machine ? wmach : nullptr, reserved
      )) {
    return FALSE;
  }

  return di_copy_ansi(wide, name, size, required);
}

WINSETUPAPI BOOL WINAPI SetupDiGetHwProfileFriendlyNameA(
  DWORD profile,
  PSTR name,
  DWORD size,
  PDWORD required
) {
  return SetupDiGetHwProfileFriendlyNameExA(
    profile, name, size, required, nullptr, nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiInstallClassExW(
  HWND owner,
  PCWSTR inf_path,
  DWORD flags,
  HSPFILEQ queue,
  const GUID *iface_class,
  PVOID reserved1,
  PVOID reserved2
) {
  (void)flags;
  (void)queue;
  (void)iface_class;
  (void)reserved1;
  (void)reserved2;

  if (!inf_path || !*inf_path) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  HINF inf = SetupOpenInfFileW(inf_path, nullptr, INF_STYLE_WIN4, nullptr);
  if (inf == INVALID_HANDLE_VALUE) {
    return FALSE;
  }

  PVOID ctx = SetupInitDefaultQueueCallback(owner);
  SetupInstallFromInfSectionW(
    owner, inf, L"ClassInstall32", SPINST_ALL, nullptr, nullptr,
    SP_COPY_NEWER, SetupDefaultQueueCallbackW, ctx, nullptr, nullptr
  );
  if (ctx) {
    SetupTermDefaultQueueCallback(ctx);
  }

  SetupCloseInfFile(inf);
  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiInstallClassW(
  HWND owner,
  PCWSTR inf_path,
  DWORD flags,
  HSPFILEQ queue
) {
  return SetupDiInstallClassExW(
    owner, inf_path, flags, queue, nullptr, nullptr, nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiInstallClassExA(
  HWND owner,
  PCSTR inf_path,
  DWORD flags,
  HSPFILEQ queue,
  const GUID *iface_class,
  PVOID reserved1,
  PVOID reserved2
) {
  if (!inf_path || !*inf_path) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WCHAR inf_w[MAX_PATH];
  if (!MultiByteToWideChar(
        CP_ACP, 0, inf_path, -1, inf_w, RTL_NUMBER_OF(inf_w)
      )) {
    return FALSE;
  }

  return SetupDiInstallClassExW(
    owner, inf_w, flags, queue, iface_class, reserved1, reserved2
  );
}

WINSETUPAPI BOOL WINAPI SetupDiInstallClassA(
  HWND owner,
  PCSTR inf_path,
  DWORD flags,
  HSPFILEQ queue
) {
  return SetupDiInstallClassExA(
    owner, inf_path, flags, queue, nullptr, nullptr, nullptr
  );
}

WINSETUPAPI BOOL WINAPI SetupDiInstallDevice(
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, device);
  if (!d) {
    return FALSE;
  }

  if (d->Inst) {
    CM_Setup_DevNode(d->Inst, 0);
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiInstallDeviceInterfaces(
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  if (!device_of(s, device)) {
    return FALSE;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiInstallDriverFiles(
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  if (device && !device_of(s, device)) {
    return FALSE;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiChangeState(
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, device);
  if (!d) {
    return FALSE;
  }

  if (d->ClassParams &&
      d->ClassParamsSize >= sizeof(SP_CLASSINSTALL_HEADER) + sizeof(DWORD)) {
    const DWORD *state_change = (const DWORD *)((const BYTE *)d->ClassParams +
                                                sizeof(SP_CLASSINSTALL_HEADER));
    if (*state_change == 1u) {
      CM_Enable_DevNode(d->Inst, 0);
    }
    else if (*state_change == 2u) {
      CM_Disable_DevNode(d->Inst, 0);
    }
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiRemoveDevice(
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, device);
  if (!d) {
    return FALSE;
  }

  if (d->Inst) {
    CM_Uninstall_DevNode(d->Inst, 0);
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiUnremoveDevice(
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, device);
  if (!d) {
    return FALSE;
  }

  if (d->Inst) {
    CM_Enable_DevNode(d->Inst, 0);
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiRestartDevices(
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, device);
  if (!d) {
    return FALSE;
  }

  if (d->Inst) {
    CM_Setup_DevNode(d->Inst, 0);
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiRegisterCoDeviceInstallers(
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  return device_of(s, device) != nullptr;
}

WINSETUPAPI BOOL WINAPI SetupDiSelectDevice(
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  if (device && !device_of(s, device)) {
    return FALSE;
  }

  return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiSelectBestCompatDrv(
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  DEVICE *d = device_of(s, device);
  if (!d) {
    return FALSE;
  }

  if (d->CompatDrivers.Count > 0) {
    d->CompatDrivers.Selected = 0;
    return TRUE;
  }

  if (d->ClassDrivers.Count > 0) {
    d->ClassDrivers.Selected = 0;
    return TRUE;
  }

  SetLastError(ERROR_NO_COMPAT_DRIVERS);
  return FALSE;
}

WINSETUPAPI BOOL WINAPI SetupDiSelectOEMDrv(
  HWND owner,
  HDEVINFO set,
  PSP_DEVINFO_DATA device
) {
  (void)owner;
  DEVICE_SET *s = set_of(set);
  if (!s) {
    return FALSE;
  }

  if (device && !device_of(s, device)) {
    return FALSE;
  }

  SetLastError(ERROR_CANCELLED);
  return FALSE;
}

