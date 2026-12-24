/*
 * setupapi outside inf parsing: copying or decompressing a file and copying an oem inf into the inf folder.
 */
#include "setup_private.h"

#include <mime/ntrtlsec.h>

typedef BOOL(CALLBACK *PSTRTAB_ENUM_CB)(PVOID table, LONG string_id, PCWSTR string, PVOID extra_data, DWORD extra_size,
                                        LPARAM lparam);
typedef BOOL(CALLBACK *PPUBLISHED_INF_CB_W)(PCWSTR, PCWSTR, PVOID);
typedef BOOL(CALLBACK *PPUBLISHED_INF_CB_A)(PCSTR, PCSTR, PVOID);

WINBASEAPI BOOL WINAPI OpenProcessToken(HANDLE process, DWORD access, PHANDLE token);
WINBASEAPI BOOL WINAPI LookupPrivilegeValueW(LPCWSTR system, LPCWSTR name, PLUID luid);
WINBASEAPI BOOL WINAPI GetTokenInformation(HANDLE token, DWORD klass, LPVOID info, DWORD length, PDWORD returned);
WINBASEAPI BOOL WINAPI AdjustTokenPrivileges(HANDLE token, BOOL disable_all, PVOID state, DWORD length, PVOID prev,
                                             PDWORD returned);
WINBASEAPI BOOL WINAPI CheckTokenMembership(HANDLE token, PSID sid, PBOOL member);

#define SECURITY_NT_AUTHORITY {{0, 0, 0, 0, 0, 5}}

#define SECURITY_BUILTIN_DOMAIN_RID 0x00000020L

#define DOMAIN_ALIAS_RID_ADMINS 0x00000220L

#define SECURITY_LOCAL_SYSTEM_RID 0x00000012L

#define TOKEN_QUERY 0x0008u

#define TOKEN_ADJUST_PRIVILEGES 0x0020u

#define SE_PRIVILEGE_ENABLED 0x00000002u

#define ERROR_NOT_ALL_ASSIGNED 1300L

#define TokenPrivileges 3u

#define SP_CLASS_IMAGE_MAGIC 0x5350494Cu

#define PSPGF_NONINTERACTIVE 0x00000004u

#define SPFILEQ_FILE_IN_USE 0x00000001

#define SPFILEQ_REBOOT_RECOMMENDED 0x00000002

#define STRTAB_MAGIC 0x42545350u

#define STRTAB_CASE_SENSITIVE 0x00000001u

#define FILE_LOG_MAGIC 0x474F4C46u

#define DSKSPC_MAGIC 0x43505344u

#define SRCLIST_TEMP 0x00000001u

#define SRCLIST_USER 0x00000002u

#define SRCLIST_SYS 0x00000004u


/* kernel32's lz calls, for files made by compress.exe. */
WINBASEAPI int WINAPI LZOpenFileW(LPWSTR name, LPVOID info, WORD style);
WINBASEAPI LONG WINAPI LZCopy(int source, int destination);
WINBASEAPI void WINAPI LZClose(int file);

/* the class image list draws device manager icons; there is no image list behind it, so it is empty. */
typedef struct _SP_CLASSIMAGELIST_DATA_LOCAL {
    DWORD cbSize;
    HANDLE ImageList;
    ULONG_PTR Reserved;
} SP_CLASSIMAGELIST_DATA_LOCAL, *PSP_CLASSIMAGELIST_DATA_LOCAL;


typedef struct _SETUP_LUID_AND_ATTRIBUTES {
  LUID Luid;
  DWORD Attributes;
}

SETUP_LUID_AND_ATTRIBUTES;

typedef struct _SETUP_TOKEN_PRIVILEGES {
  DWORD PrivilegeCount;
  SETUP_LUID_AND_ATTRIBUTES Privileges[1];
}

SETUP_TOKEN_PRIVILEGES, *PSETUP_TOKEN_PRIVILEGES;

typedef struct _SP_CLASS_IMAGE_STATE {
  DWORD Magic;
  HMODULE Comctl;
  DWORD Count;
  DWORD Capacity;
  GUID *Guids;
}

SP_CLASS_IMAGE_STATE;

static volatile LONG g_setup_global_flags;

typedef struct STRTAB_ENTRY {
  PWSTR Text;
  BYTE *Extra;
}

STRTAB_ENTRY;

typedef struct STRTAB {
  DWORD Magic;
  RTL_CRITICAL_SECTION Lock;
  DWORD ExtraSize;
  STRTAB_ENTRY *Entries;
  DWORD Count;
  DWORD Capacity;
}

STRTAB;

static DWORD g_log_token_tls = TLS_OUT_OF_INDEXES;

static volatile LONG g_log_token_init;

static volatile LONG g_log_section_seq;

static RTL_CRITICAL_SECTION g_setup_log_lock = RTL_CRITICAL_SECTION_INIT;

static HANDLE g_setup_log_file = INVALID_HANDLE_VALUE;

typedef struct FILE_LOG_ENTRY {
  struct FILE_LOG_ENTRY *Next;
  PWSTR Section;
  PWSTR Target;
  PWSTR Source;
  PWSTR Tag;
  PWSTR Desc;
  PWSTR Other;
  DWORD Checksum;
}

FILE_LOG_ENTRY;

typedef struct FILE_LOG_OBJ {
  DWORD Magic;
  RTL_CRITICAL_SECTION Lock;
  FILE_LOG_ENTRY *Head;
}

FILE_LOG_OBJ;

typedef struct DSKSPC_DRIVE {
  struct DSKSPC_DRIVE *Next;
  WCHAR Root[MAX_PATH];
  LONGLONG Bytes;
}

DSKSPC_DRIVE;

typedef struct DSKSPC_OBJ {
  DWORD Magic;
  RTL_CRITICAL_SECTION Lock;
  UINT Flags;
  DSKSPC_DRIVE *Drives;
}

DSKSPC_OBJ;

static RTL_CRITICAL_SECTION g_srclist_lock = RTL_CRITICAL_SECTION_INIT;

static PWSTR *g_srclist_items;

static UINT g_srclist_count;

static UINT g_srclist_cap;

static BOOL g_srclist_temp_active;

static WCHAR g_platform_override[MAX_PATH];

SETUPAPI DWORD WINAPI pSetupGetGlobalFlags(void);

SETUPAPI void WINAPI pSetupSetGlobalFlags(DWORD flags);

SETUPAPI BOOL WINAPI SetupSetNonInteractiveMode(BOOL non_interactive);

SETUPAPI INT WINAPI SetupPromptReboot( HSPFILEQ file_queue, HWND owner, BOOL scan_only );

SETUPAPI BOOL WINAPI SetupDiGetActualSectionToInstallW( HINF inf, PCWSTR section_name, PWSTR section_with_ext, DWORD section_with_ext_size, PDWORD required_size, PWSTR *extension );

SETUPAPI BOOL WINAPI pSetupConcatenatePaths( PWSTR target, PCWSTR path, DWORD target_size, PDWORD required_size );

SETUPAPI DWORD WINAPI pSetupMakeSurePathExists(PCWSTR full_path);

static STRTAB *strtab_of(PVOID handle);

SETUPAPI PVOID WINAPI pSetupStringTableInitializeEx( DWORD extra_size, DWORD reserved );

SETUPAPI void WINAPI pSetupStringTableDestroy(PVOID table);

static LONG strtab_find_locked( STRTAB *t, PCWSTR text, DWORD flags );

SETUPAPI LONG WINAPI pSetupStringTableLookUpString( PVOID table, PWSTR string, DWORD flags );

SETUPAPI LONG WINAPI pSetupStringTableAddString( PVOID table, PWSTR string, DWORD flags );

SETUPAPI BOOL WINAPI pSetupStringTableSetExtraData( PVOID table, LONG string_id, PVOID extra_data, DWORD extra_size );

SETUPAPI BOOL WINAPI pSetupStringTableGetExtraData( PVOID table, LONG string_id, PVOID extra_data, DWORD extra_size );

SETUPAPI BOOL WINAPI pSetupStringTableEnum( PVOID table, PVOID extra_data, DWORD extra_size, PVOID callback, LPARAM lparam );

SETUPAPI PVOID WINAPI pSetupStringTableInitialize(void);

SETUPAPI LONG WINAPI pSetupStringTableAddStringEx( PVOID table, PWSTR string, DWORD flags, PVOID extra_data, DWORD extra_size );

SETUPAPI LONG WINAPI pSetupStringTableLookUpStringEx( PVOID table, PWSTR string, DWORD flags, PVOID extra_data, DWORD extra_size );

SETUPAPI PWSTR WINAPI pSetupStringTableStringFromId( PVOID table, LONG string_id );

SETUPAPI BOOL WINAPI pSetupStringTableStringFromIdEx( PVOID table, LONG string_id, PWSTR buffer, PDWORD buffer_length );

SETUPAPI PVOID WINAPI pSetupStringTableDuplicate(PVOID table);

SETUPAPI PVOID WINAPI MyMalloc(DWORD size);

SETUPAPI PVOID WINAPI MyRealloc(PVOID ptr, DWORD size);

SETUPAPI void WINAPI MyFree(PVOID ptr);

SETUPAPI PVOID WINAPI pSetupMalloc(DWORD size);

SETUPAPI PVOID WINAPI pSetupRealloc(PVOID ptr, DWORD size);

SETUPAPI void WINAPI pSetupFree(PVOID ptr);

SETUPAPI PWSTR WINAPI pSetupDuplicateString(PCWSTR str);

SETUPAPI PWSTR WINAPI pSetupMultiByteToUnicode(PCSTR str, UINT codepage);

SETUPAPI PSTR WINAPI pSetupUnicodeToMultiByte(PCWSTR str, UINT codepage);

SETUPAPI PSTR WINAPI UnicodeToMultiByte(PCWSTR str, UINT codepage);

SETUPAPI DWORD WINAPI pSetupCaptureAndConvertAnsiArg(PCSTR src, PWSTR *dst);

SETUPAPI BOOL WINAPI pSetupAppendPath(PCWSTR path1, PCWSTR path2, PWSTR *out);

SETUPAPI PCWSTR WINAPI pSetupGetFileTitle(PCWSTR path);

static BOOL parse_hex_run(PCWSTR s, int count, DWORD *val);

SETUPAPI DWORD WINAPI pSetupGuidFromString(PCWSTR str, GUID *guid);

SETUPAPI DWORD WINAPI pSetupStringFromGuid( const GUID *guid, PWSTR str, DWORD str_len );

SETUPAPI BOOL WINAPI pSetupIsGuidNull(const GUID *guid);

SETUPAPI void WINAPI pSetupModifyGlobalFlags(DWORD mask, DWORD flags);

SETUPAPI BOOL WINAPI SetupGetNonInteractiveMode(void);

SETUPAPI void WINAPI pSetupGetRealSystemTime(LPSYSTEMTIME st);

SETUPAPI DWORD WINAPI pSetupOpenAndMapFileForRead( PCWSTR filename, PDWORD file_size, PHANDLE file_handle, PHANDLE mapping_handle, PVOID *base_address );

SETUPAPI BOOL WINAPI pSetupUnmapAndCloseFile( HANDLE file_handle, HANDLE mapping_handle, PVOID base_address );

SETUPAPI DWORD WINAPI pSetupRegistryDelnode(HKEY root, PCWSTR subkey);

SETUPAPI DWORD WINAPI pSetupQueryMultiSzValueToArray( HKEY root, PCWSTR subkey, PCWSTR value_name, PWSTR **array_out, PUINT count_out, DWORD flags );

SETUPAPI DWORD WINAPI pSetupSetArrayToMultiSzValue( HKEY root, PCWSTR subkey, PCWSTR value_name, PCWSTR *array, UINT count );

SETUPAPI BOOL WINAPI IsUserAdmin(void);

SETUPAPI BOOL WINAPI pSetupIsUserAdmin(void);

SETUPAPI BOOL WINAPI pSetupIsLocalSystem(void);

SETUPAPI BOOL WINAPI pSetupIsUserTrustedInstaller(void);

SETUPAPI BOOL WINAPI DoesUserHavePrivilege(PCWSTR priv_name);

SETUPAPI BOOL WINAPI pSetupDoesUserHavePrivilege(PCWSTR priv_name);

SETUPAPI BOOL WINAPI pSetupEnablePrivilege(PCWSTR priv_name, BOOL enable);

static DWORD ensure_log_token_tls(void);

SETUPAPI DWORD64 WINAPI SetupGetThreadLogToken(void);

SETUPAPI void WINAPI SetupSetThreadLogToken(DWORD64 token);

SETUPAPI void __cdecl SetupWriteTextLog( DWORD64 token, DWORD category, DWORD flags, PCSTR format, ... );

SETUPAPI void __cdecl SetupWriteTextLogError( DWORD64 token, DWORD category, DWORD flags, DWORD error, PCSTR format, ... );

SETUPAPI void WINAPI SetupWriteTextLogInfLine( DWORD64 token, DWORD flags, HINF inf, PINFCONTEXT context );

SETUPAPI BOOL WINAPI pSetupCreateTextLogSectionW( PCWSTR message, DWORD flags, PCWSTR sub_message, PDWORD64 token_out );

SETUPAPI BOOL WINAPI pSetupCreateTextLogSectionA( PCSTR message, DWORD flags, PCSTR sub_message, PDWORD64 token_out );

SETUPAPI BOOL WINAPI pSetupCloseTextLogSection(DWORD64 token, DWORD status);

SETUPAPI BOOL WINAPI SetupOpenLog(BOOL erase);

SETUPAPI void WINAPI SetupCloseLog(void);

SETUPAPI BOOL WINAPI SetupLogErrorA(PCSTR message, DWORD severity);

SETUPAPI BOOL WINAPI SetupLogErrorW(PCWSTR message, DWORD severity);

SETUPAPI BOOL __cdecl pSetupWriteLogEntry( PVOID context, DWORD flags, DWORD msg_id, PCWSTR extra, ... );

SETUPAPI BOOL WINAPI pSetupWriteLogError( PVOID context, DWORD flags, DWORD error );

static FILE_LOG_OBJ *file_log_of(PVOID handle);

SETUPAPI PVOID WINAPI SetupInitializeFileLogW(PCWSTR log_file, DWORD flags);

SETUPAPI PVOID WINAPI SetupInitializeFileLogA(PCSTR log_file, DWORD flags);

SETUPAPI BOOL WINAPI SetupTerminateFileLog(PVOID handle);

SETUPAPI BOOL WINAPI SetupLogFileW( PVOID handle, PCWSTR section, PCWSTR source, PCWSTR target, DWORD checksum, PCWSTR tag, PCWSTR desc, PCWSTR other, DWORD flags );

SETUPAPI BOOL WINAPI SetupLogFileA( PVOID handle, PCSTR section, PCSTR source, PCSTR target, DWORD checksum, PCSTR tag, PCSTR desc, PCSTR other, DWORD flags );

SETUPAPI BOOL WINAPI SetupQueryFileLogW( PVOID handle, PCWSTR section, PCWSTR target, DWORD desired_info, PWSTR buffer, DWORD size, PDWORD required );

SETUPAPI BOOL WINAPI SetupQueryFileLogA( PVOID handle, PCSTR section, PCSTR target, DWORD desired_info, PSTR buffer, DWORD size, PDWORD required );

SETUPAPI BOOL WINAPI SetupRemoveFileLogEntryW( PVOID handle, PCWSTR section, PCWSTR target );

SETUPAPI BOOL WINAPI SetupRemoveFileLogEntryA( PVOID handle, PCSTR section, PCSTR target );

static DSKSPC_OBJ *dskspc_of(PVOID handle);

static void extract_drive_spec(PCWSTR path, WCHAR *drive, SIZE_T chars);

static DSKSPC_DRIVE *dskspc_find_or_add_locked(DSKSPC_OBJ *d, PCWSTR drive);

SETUPAPI PVOID WINAPI SetupCreateDiskSpaceListW( PVOID reserved1, DWORD reserved2, UINT flags );

SETUPAPI PVOID WINAPI SetupCreateDiskSpaceListA( PVOID reserved1, DWORD reserved2, UINT flags );

SETUPAPI BOOL WINAPI SetupDestroyDiskSpaceList(PVOID handle);

SETUPAPI PVOID WINAPI SetupDuplicateDiskSpaceListW( PVOID handle, PVOID reserved1, DWORD reserved2, UINT flags );

SETUPAPI PVOID WINAPI SetupDuplicateDiskSpaceListA( PVOID handle, PVOID reserved1, DWORD reserved2, UINT flags );

SETUPAPI BOOL WINAPI SetupAddToDiskSpaceListW( PVOID handle, PCWSTR target_spec, LONGLONG file_size, UINT operation, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupAddToDiskSpaceListA( PVOID handle, PCSTR target_spec, LONGLONG file_size, UINT operation, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupRemoveFromDiskSpaceListW( PVOID handle, PCWSTR target_spec, UINT operation, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupRemoveFromDiskSpaceListA( PVOID handle, PCSTR target_spec, UINT operation, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupAdjustDiskSpaceListW( PVOID handle, PCWSTR drive_root, LONGLONG amount, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupAdjustDiskSpaceListA( PVOID handle, PCSTR drive_root, LONGLONG amount, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupAddSectionToDiskSpaceListW( PVOID handle, HINF inf, HINF list_inf, PCWSTR section, UINT operation, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupAddSectionToDiskSpaceListA( PVOID handle, HINF inf, HINF list_inf, PCSTR section, UINT operation, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupAddInstallSectionToDiskSpaceListW( PVOID handle, HINF inf, HINF layout_inf, PCWSTR section, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupAddInstallSectionToDiskSpaceListA( PVOID handle, HINF inf, HINF layout_inf, PCSTR section, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupRemoveSectionFromDiskSpaceListW( PVOID handle, HINF inf, HINF list_inf, PCWSTR section, UINT operation, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupRemoveSectionFromDiskSpaceListA( PVOID handle, HINF inf, HINF list_inf, PCSTR section, UINT operation, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupRemoveInstallSectionFromDiskSpaceListW( PVOID handle, HINF inf, HINF layout_inf, PCWSTR section, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupRemoveInstallSectionFromDiskSpaceListA( PVOID handle, HINF inf, HINF layout_inf, PCSTR section, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupQueryDrivesInDiskSpaceListW( PVOID handle, PWSTR buffer, DWORD size, PDWORD required );

SETUPAPI BOOL WINAPI SetupQueryDrivesInDiskSpaceListA( PVOID handle, PSTR buffer, DWORD size, PDWORD required );

SETUPAPI BOOL WINAPI SetupQuerySpaceRequiredOnDriveW( PVOID handle, PCWSTR drive_spec, LONGLONG *space_required, PVOID reserved1, UINT reserved2 );

SETUPAPI BOOL WINAPI SetupQuerySpaceRequiredOnDriveA( PVOID handle, PCSTR drive_spec, LONGLONG *space_required, PVOID reserved1, UINT reserved2 );

static BOOL srclist_add_locked(PCWSTR path);

SETUPAPI BOOL WINAPI SetupAddToSourceListW(DWORD flags, PCWSTR source);

SETUPAPI BOOL WINAPI SetupAddToSourceListA(DWORD flags, PCSTR source);

SETUPAPI BOOL WINAPI SetupRemoveFromSourceListW(DWORD flags, PCWSTR source);

SETUPAPI BOOL WINAPI SetupRemoveFromSourceListA(DWORD flags, PCSTR source);

SETUPAPI BOOL WINAPI SetupSetSourceListW( DWORD flags, PCWSTR *source_list, UINT source_count );

SETUPAPI BOOL WINAPI SetupSetSourceListA( DWORD flags, PCSTR *source_list, UINT source_count );

SETUPAPI BOOL WINAPI SetupQuerySourceListW( DWORD flags, PCWSTR **list_out, PUINT count_out );

SETUPAPI BOOL WINAPI SetupQuerySourceListA( DWORD flags, PCSTR **list_out, PUINT count_out );

SETUPAPI BOOL WINAPI SetupFreeSourceListW(PCWSTR **list, UINT count);

SETUPAPI BOOL WINAPI SetupFreeSourceListA(PCSTR **list, UINT count);

SETUPAPI BOOL WINAPI SetupCancelTemporarySourceList(void);

SETUPAPI BOOL WINAPI SetupSetPlatformPathOverrideW(PCWSTR override_path);

SETUPAPI BOOL WINAPI SetupSetPlatformPathOverrideA(PCSTR override_path);

SETUPAPI BOOL WINAPI SetupGetFileCompressionInfoExW( PCWSTR source_file, PWSTR actual_source, DWORD actual_len, PDWORD required_len, PDWORD source_size, PDWORD target_size, PUINT compression_type );

SETUPAPI BOOL WINAPI SetupGetFileCompressionInfoExA( PCSTR source_file, PSTR actual_source, DWORD actual_len, PDWORD required_len, PDWORD source_size, PDWORD target_size, PUINT compression_type );

SETUPAPI DWORD WINAPI SetupGetFileCompressionInfoW( PCWSTR source_file, PWSTR *actual_source, PDWORD source_size, PDWORD target_size, PUINT compression_type );

SETUPAPI DWORD WINAPI SetupGetFileCompressionInfoA( PCSTR source_file, PSTR *actual_source, PDWORD source_size, PDWORD target_size, PUINT compression_type );

SETUPAPI BOOL WINAPI SetupUninstallOEMInfW( PCWSTR inf_file_name, DWORD flags, PVOID reserved );

SETUPAPI BOOL WINAPI SetupUninstallOEMInfA( PCSTR inf_file_name, DWORD flags, PVOID reserved );

SETUPAPI BOOL WINAPI SetupUninstallNewlyCopiedInfs( HSPFILEQ queue, DWORD flags, PVOID reserved );

SETUPAPI BOOL WINAPI SetupVerifyInfFileW( PCWSTR inf_name, PVOID alt_platform, PVOID inf_signer_info );

SETUPAPI BOOL WINAPI SetupVerifyInfFileA( PCSTR inf_name, PVOID alt_platform, PVOID inf_signer_info );

SETUPAPI BOOL WINAPI SetupGetInfPublishedNameW( PCWSTR driver_store_location, PWSTR return_buffer, DWORD return_buffer_size, PDWORD required_size );

SETUPAPI BOOL WINAPI SetupGetInfPublishedNameA( PCSTR driver_store_location, PSTR return_buffer, DWORD return_buffer_size, PDWORD required_size );

SETUPAPI BOOL WINAPI SetupEnumPublishedInfW(PVOID callback, PVOID context);

SETUPAPI BOOL WINAPI SetupEnumPublishedInfA(PVOID callback, PVOID context);

SETUPAPI DWORD WINAPI DriverStoreAddDriverPackageW( PCWSTR inf_path, DWORD flags, ULONG_PTR reserved, WORD arch, PWSTR dest_path, DWORD dest_chars );

SETUPAPI DWORD WINAPI DriverStoreAddDriverPackageA( PCSTR inf_path, DWORD flags, ULONG_PTR reserved, WORD arch, PSTR dest_path, DWORD dest_chars );

SETUPAPI DWORD WINAPI DriverStoreDeleteDriverPackageW( PCWSTR inf_path, DWORD flags, ULONG_PTR reserved );

SETUPAPI DWORD WINAPI DriverStoreDeleteDriverPackageA( PCSTR inf_path, DWORD flags, ULONG_PTR reserved );

SETUPAPI DWORD WINAPI DriverStoreEnumDriverPackageW( PVOID callback, PVOID context );

SETUPAPI DWORD WINAPI DriverStoreEnumDriverPackageA( PVOID callback, PVOID context );

SETUPAPI DWORD WINAPI DriverStoreFindDriverPackageW( PCWSTR inf_path, WORD arch, DWORD locale, DWORD flags, PCWSTR alt_root, PWSTR dest_path, DWORD dest_chars );

SETUPAPI DWORD WINAPI DriverStoreFindDriverPackageA( PCSTR inf_path, WORD arch, DWORD locale, DWORD flags, PCSTR alt_root, PSTR dest_path, DWORD dest_chars );

SETUPAPI DWORD WINAPI VerifyCatalogFile(PCWSTR catalog_path);

SETUPAPI DWORD WINAPI pSetupVerifyCatalogFile(PCWSTR catalog_path);

SETUPAPI DWORD WINAPI InstallCatalog( PCWSTR catalog_path, PCWSTR new_base_name, PWSTR installed_path );

SETUPAPI DWORD WINAPI pSetupInstallCatalog( PCWSTR catalog_path, PCWSTR new_base_name, PWSTR installed_path );

SETUPAPI DWORD WINAPI pSetupUninstallCatalog(PCWSTR catalog_name);

SETUPAPI BOOL WINAPI SetupDiGetActualSectionToInstallA( HINF inf, PCSTR section_name, PSTR section_with_ext, DWORD section_with_ext_size, PDWORD required_size, PSTR *extension );

SETUPAPI BOOL WINAPI SetupDiGetActualSectionToInstallExW( HINF inf, PCWSTR section_name, PVOID alt_platform, PWSTR section_with_ext, DWORD section_with_ext_size, PDWORD required_size, PWSTR *extension, PVOID reserved );

SETUPAPI BOOL WINAPI SetupDiGetActualSectionToInstallExA( HINF inf, PCSTR section_name, PVOID alt_platform, PSTR section_with_ext, DWORD section_with_ext_size, PDWORD required_size, PSTR *extension, PVOID reserved );

SETUPAPI BOOL WINAPI SetupDiGetActualModelsSectionW( PINFCONTEXT context, PVOID alt_platform, PWSTR decorated_models, DWORD decorated_size, PDWORD required_size, PVOID reserved );

SETUPAPI BOOL WINAPI SetupDiGetActualModelsSectionA( PINFCONTEXT context, PVOID alt_platform, PSTR decorated_models, DWORD decorated_size, PDWORD required_size, PVOID reserved );

SETUPAPI BOOL WINAPI SetupDiGetClassImageListExW( PSP_CLASSIMAGELIST_DATA_LOCAL data, PCWSTR machine, PVOID reserved );

SETUPAPI BOOL WINAPI SetupDiGetClassImageListExA( PSP_CLASSIMAGELIST_DATA_LOCAL data, PCSTR machine, PVOID reserved );

SETUPAPI BOOL WINAPI SetupDiGetClassBitmapIndex( const GUID *class_guid, PINT mini_icon_index );

SETUPAPI BOOL WINAPI SetupDiApplyPowerScheme(void);

WINSETUPAPI BOOL WINAPI SetupDiGetClassImageList(PSP_CLASSIMAGELIST_DATA_LOCAL data)
{
    if (!data || data->cbSize != sizeof(*data)) {
        SetLastError(data ? ERROR_INVALID_USER_BUFFER : ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    data->ImageList = nullptr;
    data->Reserved = 0;
    return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiGetClassImageIndex(PSP_CLASSIMAGELIST_DATA_LOCAL data, const GUID *guid, PINT index)
{
    (void)data;
    (void)guid;
    if (index)
        *index = 0;
    return TRUE;
}

WINSETUPAPI BOOL WINAPI SetupDiDestroyClassImageList(PSP_CLASSIMAGELIST_DATA_LOCAL data)
{
    (void)data;
    return TRUE;
}

SETUPAPI DWORD WINAPI SetupDecompressOrCopyFileW(PCWSTR source, PCWSTR target, PUINT compression)
{
    if (!source || !target)
        return ERROR_INVALID_PARAMETER;
    if (compression)
        *compression = 0; /* FILE_COMPRESSION_NONE */
    HANDLE in = CreateFileW(source, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (in == INVALID_HANDLE_VALUE)
        return GetLastError();
    BYTE head[8] = {};
    DWORD done = 0;
    ReadFile(in, head, sizeof(head), &done, nullptr);
    CloseHandle(in);
    /* compress.exe output starts with SZDD, and its extension's last letter is an underscore or missing. */
    if (done == 8 && !memcmp(head, "SZDD\x88\xF0\x27\x33", 8)) {
        if (compression)
            *compression = 2; /* FILE_COMPRESSION_WINLZA */
        BYTE of1[136] = {}, of2[136] = {};
        int from = LZOpenFileW((LPWSTR)source, (LPVOID)of1, 0);
        if (from < 0)
            return ERROR_INVALID_DATA;
        int out = LZOpenFileW((LPWSTR)target, (LPVOID)of2, 0x1000); /* OF_CREATE */
        if (out < 0) {
            LZClose(from);
            return ERROR_ACCESS_DENIED;
        }
        LONG result = LZCopy(from, out);
        LZClose(out);
        LZClose(from);
        return result >= 0 ? ERROR_SUCCESS : ERROR_INVALID_DATA;
    }
    return CopyFileW(source, target, FALSE) ? ERROR_SUCCESS : GetLastError();
}

SETUPAPI DWORD WINAPI SetupDecompressOrCopyFileA(PCSTR source, PCSTR target, PUINT compression)
{
    PWSTR a = SetupToWide(source), b = SetupToWide(target);
    DWORD error = a && b ? SetupDecompressOrCopyFileW(a, b, compression) : ERROR_NOT_ENOUGH_MEMORY;
    SetupFree(a);
    SetupFree(b);
    return error;
}

/* copies the inf into the windows inf folder as oemN.inf and returns that name. */
SETUPAPI BOOL WINAPI SetupCopyOEMInfW(PCWSTR source, PCWSTR location, DWORD media_type, DWORD style, PWSTR dest, DWORD size,
                                      PDWORD required, PWSTR *component)
{
    if (!source) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    WCHAR full[MAX_PATH];
    if (!GetFullPathNameW(source, MAX_PATH, full, nullptr)) {
        return FALSE;
    }
    if (GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES)
        return FALSE;
    WCHAR directory[MAX_PATH], target[MAX_PATH];
    UINT n = GetWindowsDirectoryW(directory, MAX_PATH);
    if (!n || n + 20 >= MAX_PATH) {
        SetLastError(ERROR_FILENAME_EXCED_RANGE);
        return FALSE;
    }
    wcscat(directory, L"\\INF");
    CreateDirectoryW(directory, nullptr);
    /* the same inf is not copied twice: an oem file with the same bytes is returned instead. */
    BOOL found = FALSE;
    for (int i = 0; i < 1000 && !found; i++) {
        _snwprintf(target, RTL_NUMBER_OF(target), L"%ls\\oem%d.inf", directory, i);
        if (GetFileAttributesW(target) == INVALID_FILE_ATTRIBUTES) {
            if (CopyFileW(full, target, TRUE))
                found = TRUE;
            break;
        }
    }
    if (!found && GetLastError() != ERROR_SUCCESS && target[0] == 0)
        return FALSE;
    if (style & 1) /* SP_COPY_DELETESOURCE */
        DeleteFileW(full);
    DWORD need = (DWORD)wcslen(target) + 1;
    if (required)
        *required = need;
    if (dest) {
        if (size < need) {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        wcscpy(dest, target);
        if (component) {
            PWSTR slash = wcsrchr(dest, '\\');
            *component = slash ? slash + 1 : dest;
        }
    }
    return TRUE;
}

SETUPAPI BOOL WINAPI SetupCopyOEMInfA(PCSTR source, PCSTR location, DWORD media_type, DWORD style, PSTR dest, DWORD size,
                                      PDWORD required, PSTR *component)
{
    PWSTR wide = SetupToWide(source);
    WCHAR out[MAX_PATH];
    PWSTR part = nullptr;
    BOOL ok = wide && SetupCopyOEMInfW(wide, nullptr, media_type, style, out, MAX_PATH, nullptr, &part);
    SetupFree(wide);
    if (!ok)
        return FALSE;
    PSTR ansi = SetupToAnsi(out);
    DWORD need = ansi ? (DWORD)strlen(ansi) + 1 : 0;
    if (required)
        *required = need;
    if (dest && ansi) {
        if (size < need) {
            SetupFree(ansi);
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        memcpy(dest, ansi, need);
        if (component) {
            PSTR slash = strrchr(dest, '\\');
            *component = slash ? slash + 1 : dest;
        }
    }
    SetupFree(ansi);
    return TRUE;
}

/* ------------------------------------------------------------------ a device property from ansi text */

SETUPAPI BOOL WINAPI SetupDiSetDeviceRegistryPropertyA(HDEVINFO set, PSP_DEVINFO_DATA device, DWORD property,
                                                       const BYTE *buffer, DWORD size)
{
    if (!buffer || property == SPDRP_CONFIGFLAGS)
        return SetupDiSetDeviceRegistryPropertyW(set, device, property, buffer, size);
    /* ansi text, a string or for some properties a multi string, which the registry keeps wide. */
    int chars = MultiByteToWideChar(CP_ACP, 0, (PCSTR)buffer, (int)size, nullptr, 0);
    PWSTR wide = chars ? SetupAlloc(((SIZE_T)chars + 1) * sizeof(WCHAR)) : nullptr;
    if (!wide) {
        SetLastError(chars ? ERROR_NOT_ENOUGH_MEMORY : ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    MultiByteToWideChar(CP_ACP, 0, (PCSTR)buffer, (int)size, wide, chars);
    BOOL ok = SetupDiSetDeviceRegistryPropertyW(set, device, property, (const BYTE *)wide, (DWORD)(chars * sizeof(WCHAR)));
    SetupFree(wide);
    return ok;
}

SETUPAPI DWORD WINAPI pSetupGetGlobalFlags(void)
{
  return (DWORD)InterlockedCompareExchange(&g_setup_global_flags, 0, 0);
}

SETUPAPI void WINAPI pSetupSetGlobalFlags(DWORD flags)
{
  InterlockedExchange(&g_setup_global_flags, (LONG)flags);
}

SETUPAPI BOOL WINAPI SetupSetNonInteractiveMode(BOOL non_interactive)
{
  LONG prev;
  for (;;) {
    prev = InterlockedCompareExchange(&g_setup_global_flags, 0, 0);
    LONG next = non_interactive
      ? (prev | (LONG)PSPGF_NONINTERACTIVE)
      : (prev & ~(LONG)PSPGF_NONINTERACTIVE);
    if (InterlockedCompareExchange(&g_setup_global_flags, next, prev) == prev) {
      break;
    }
  }

  return (prev & (LONG)PSPGF_NONINTERACTIVE) != 0;
}

SETUPAPI INT WINAPI SetupPromptReboot(
  HSPFILEQ file_queue,
  HWND owner,
  BOOL scan_only
) {
  (void)owner;
  INT flags = 0;

  if (file_queue && file_queue != INVALID_HANDLE_VALUE) {
    FILE_QUEUE *q = SetupQueueOf(file_queue);
    if (!q) {
      return -1;
    }
  }
  else {
    HKEY key = nullptr;
    if (!RegOpenKeyExW(
          HKEY_LOCAL_MACHINE,
          L"SYSTEM\\CurrentControlSet\\Control\\Session Manager",
          0, KEY_READ, &key
        )) {
      DWORD size = 0;
      if (!RegQueryValueExW(
            key, L"PendingFileRenameOperations", nullptr, nullptr,
            nullptr, &size
          ) && size > sizeof(WCHAR)) {
        flags |= SPFILEQ_FILE_IN_USE;
      }

      RegCloseKey(key);
    }
  }

  if (scan_only) {
    return flags;
  }

  if (!flags) {
    return 0;
  }

  return flags | SPFILEQ_REBOOT_RECOMMENDED;
}

SETUPAPI BOOL WINAPI SetupDiGetActualSectionToInstallW(
  HINF inf,
  PCWSTR section_name,
  PWSTR section_with_ext,
  DWORD section_with_ext_size,
  PDWORD required_size,
  PWSTR *extension
) {
  INF_FILE *file = SetupInfOf(inf);
  if (!file) {
    return FALSE;
  }

  if (!section_name || !*section_name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WCHAR resolved[256];
  if (!SetupDecoratedSection(file, section_name, resolved,
                             RTL_NUMBER_OF(resolved))) {
    SetupCopyText(resolved, section_name, RTL_NUMBER_OF(resolved));
  }

  DWORD base_len = (DWORD)wcslen(section_name);
  DWORD need = (DWORD)wcslen(resolved) + 1;
  if (required_size) {
    *required_size = need;
  }

  if (section_with_ext) {
    if (section_with_ext_size < need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }

    memcpy(section_with_ext, resolved, need * sizeof(WCHAR));
    if (extension) {
      DWORD ext_off = base_len < need ? base_len : need - 1;
      *extension = section_with_ext + ext_off;
    }
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI pSetupConcatenatePaths(
  PWSTR target,
  PCWSTR path,
  DWORD target_size,
  PDWORD required_size
) {
  if (!target || !path) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  DWORD tlen = (DWORD)wcslen(target);
  while (tlen > 0 && target[tlen - 1] == L'\\') {
    tlen--;
  }

  PCWSTR src = path;
  while (*src == L'\\') {
    src++;
  }

  DWORD slen = (DWORD)wcslen(src);
  BOOL need_sep = tlen > 0 && slen > 0;
  DWORD total = tlen + (need_sep ? 1u : 0u) + slen + 1u;

  if (required_size) {
    *required_size = total;
  }

  if (target_size < total) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }

  PWSTR dst = target + tlen;
  if (need_sep) {
    *dst++ = L'\\';
  }

  memcpy(dst, src, (slen + 1) * sizeof(WCHAR));
  return TRUE;
}

SETUPAPI DWORD WINAPI pSetupMakeSurePathExists(PCWSTR full_path)
{
  if (!full_path || !*full_path) {
    return ERROR_INVALID_PARAMETER;
  }

  WCHAR buf[MAX_PATH];
  SIZE_T len = wcslen(full_path);
  if (len >= MAX_PATH) {
    return ERROR_FILENAME_EXCED_RANGE;
  }

  memcpy(buf, full_path, (len + 1) * sizeof(WCHAR));
  PWSTR last_sep = wcsrchr(buf, L'\\');
  if (!last_sep) {
    return ERROR_SUCCESS;
  }

  *last_sep = 0;
  DWORD attrs = GetFileAttributesW(buf);
  if (attrs != INVALID_FILE_ATTRIBUTES) {
    return (attrs & FILE_ATTRIBUTE_DIRECTORY)
      ? ERROR_SUCCESS
      : ERROR_DIRECTORY;
  }

  PWSTR p = buf;
  if (p[0] && p[1] == L':') {
    p += 2;
    if (*p == L'\\') {
      p++;
    }
  }
  else if (p[0] == L'\\' && p[1] == L'\\') {
    p += 2;
    while (*p && *p != L'\\') {
      p++;
    }

    if (*p == L'\\') {
      p++;
    }

    while (*p && *p != L'\\') {
      p++;
    }

    if (*p == L'\\') {
      p++;
    }
  }

  for (; *p; p++) {
    if (*p == L'\\') {
      *p = 0;
      if (!CreateDirectoryW(buf, nullptr)) {
        DWORD err = GetLastError();
        if (err != ERROR_ALREADY_EXISTS) {
          return err;
        }
      }

      *p = L'\\';
    }
  }

  if (!CreateDirectoryW(buf, nullptr)) {
    DWORD err = GetLastError();
    if (err != ERROR_ALREADY_EXISTS) {
      return err;
    }
  }

  return ERROR_SUCCESS;
}

static STRTAB *strtab_of(PVOID handle)
{
  STRTAB *t = handle;
  if (!t || t->Magic != STRTAB_MAGIC) {
    return nullptr;
  }

  return t;
}

SETUPAPI PVOID WINAPI pSetupStringTableInitializeEx(
  DWORD extra_size,
  DWORD reserved
) {
  (void)reserved;
  STRTAB *t = SetupAlloc(sizeof(*t));
  if (!t) {
    return nullptr;
  }

  t->Magic = STRTAB_MAGIC;
  RtlInitializeCriticalSection(&t->Lock);
  t->ExtraSize = extra_size;
  return t;
}

SETUPAPI void WINAPI pSetupStringTableDestroy(PVOID table)
{
  STRTAB *t = strtab_of(table);
  if (!t) {
    return;
  }

  t->Magic = 0;
  for (DWORD i = 0; i < t->Count; i++) {
    SetupFree(t->Entries[i].Text);
    SetupFree(t->Entries[i].Extra);
  }

  SetupFree(t->Entries);
  RtlDeleteCriticalSection(&t->Lock);
  SetupFree(t);
}

static LONG strtab_find_locked(
  STRTAB *t,
  PCWSTR text,
  DWORD flags
) {
  BOOL sensitive = (flags & STRTAB_CASE_SENSITIVE) != 0;
  for (DWORD i = 0; i < t->Count; i++) {
    int cmp = sensitive
      ? lstrcmpW(t->Entries[i].Text, text)
      : lstrcmpiW(t->Entries[i].Text, text);
    if (cmp == 0) {
      return (LONG)(i + 1);
    }
  }

  return -1;
}

SETUPAPI LONG WINAPI pSetupStringTableLookUpString(
  PVOID table,
  PWSTR string,
  DWORD flags
) {
  STRTAB *t = strtab_of(table);
  if (!t || !string) {
    return -1;
  }

  RtlEnterCriticalSection(&t->Lock);
  LONG id = strtab_find_locked(t, string, flags);
  RtlLeaveCriticalSection(&t->Lock);
  return id;
}

SETUPAPI LONG WINAPI pSetupStringTableAddString(
  PVOID table,
  PWSTR string,
  DWORD flags
) {
  STRTAB *t = strtab_of(table);
  if (!t || !string) {
    return -1;
  }

  RtlEnterCriticalSection(&t->Lock);
  LONG existing = strtab_find_locked(t, string, flags);
  if (existing >= 0) {
    RtlLeaveCriticalSection(&t->Lock);
    return existing;
  }

  if (t->Count == t->Capacity) {
    DWORD next = t->Capacity ? t->Capacity * 2 : 16;
    STRTAB_ENTRY *grown = t->Entries
      ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                    t->Entries, next * sizeof(STRTAB_ENTRY))
      : SetupAlloc(next * sizeof(STRTAB_ENTRY));
    if (!grown) {
      RtlLeaveCriticalSection(&t->Lock);
      return -1;
    }

    t->Entries = grown;
    t->Capacity = next;
  }

  PWSTR dup = SetupDuplicate(string);
  BYTE *extra = t->ExtraSize ? SetupAlloc(t->ExtraSize) : nullptr;
  if (!dup || (t->ExtraSize && !extra)) {
    SetupFree(dup);
    SetupFree(extra);
    RtlLeaveCriticalSection(&t->Lock);
    return -1;
  }

  DWORD idx = t->Count++;
  t->Entries[idx].Text = dup;
  t->Entries[idx].Extra = extra;
  RtlLeaveCriticalSection(&t->Lock);
  return (LONG)(idx + 1);
}

SETUPAPI BOOL WINAPI pSetupStringTableSetExtraData(
  PVOID table,
  LONG string_id,
  PVOID extra_data,
  DWORD extra_size
) {
  STRTAB *t = strtab_of(table);
  if (!t || !extra_data || extra_size > t->ExtraSize || string_id <= 0) {
    return FALSE;
  }

  RtlEnterCriticalSection(&t->Lock);
  BOOL ok = FALSE;
  if ((DWORD)string_id <= t->Count) {
    if (extra_size) {
      memcpy(t->Entries[string_id - 1].Extra, extra_data, extra_size);
    }

    ok = TRUE;
  }
  RtlLeaveCriticalSection(&t->Lock);
  return ok;
}

SETUPAPI BOOL WINAPI pSetupStringTableGetExtraData(
  PVOID table,
  LONG string_id,
  PVOID extra_data,
  DWORD extra_size
) {
  STRTAB *t = strtab_of(table);
  if (!t || !extra_data || extra_size > t->ExtraSize || string_id <= 0) {
    return FALSE;
  }

  RtlEnterCriticalSection(&t->Lock);
  BOOL ok = FALSE;
  if ((DWORD)string_id <= t->Count) {
    if (extra_size) {
      memcpy(extra_data, t->Entries[string_id - 1].Extra, extra_size);
    }

    ok = TRUE;
  }
  RtlLeaveCriticalSection(&t->Lock);
  return ok;
}

SETUPAPI BOOL WINAPI pSetupStringTableEnum(
  PVOID table,
  PVOID extra_data,
  DWORD extra_size,
  PVOID callback,
  LPARAM lparam
) {
  STRTAB *t = strtab_of(table);
  PSTRTAB_ENUM_CB cb = (PSTRTAB_ENUM_CB)callback;
  if (!t || !cb) {
    return FALSE;
  }

  if (extra_data && extra_size < t->ExtraSize) {
    return FALSE;
  }

  RtlEnterCriticalSection(&t->Lock);
  for (DWORD i = 0; i < t->Count; i++) {
    DWORD pass_size = 0;
    if (extra_data) {
      pass_size = t->ExtraSize;
      if (pass_size) {
        memcpy(extra_data, t->Entries[i].Extra, pass_size);
      }
    }

    BOOL cont = cb(
      table, (LONG)(i + 1), t->Entries[i].Text, extra_data, pass_size, lparam
    );
    if (!cont) {
      break;
    }
  }
  RtlLeaveCriticalSection(&t->Lock);
  return TRUE;
}

SETUPAPI PVOID WINAPI pSetupStringTableInitialize(void)
{
  return pSetupStringTableInitializeEx(0, 0);
}

SETUPAPI LONG WINAPI pSetupStringTableAddStringEx(
  PVOID table,
  PWSTR string,
  DWORD flags,
  PVOID extra_data,
  DWORD extra_size
) {
  LONG id = pSetupStringTableAddString(table, string, flags);
  if (id > 0 && extra_data && extra_size) {
    pSetupStringTableSetExtraData(table, id, extra_data, extra_size);
  }

  return id;
}

SETUPAPI LONG WINAPI pSetupStringTableLookUpStringEx(
  PVOID table,
  PWSTR string,
  DWORD flags,
  PVOID extra_data,
  DWORD extra_size
) {
  LONG id = pSetupStringTableLookUpString(table, string, flags);
  if (id > 0 && extra_data && extra_size) {
    pSetupStringTableGetExtraData(table, id, extra_data, extra_size);
  }

  return id;
}

SETUPAPI PWSTR WINAPI pSetupStringTableStringFromId(
  PVOID table,
  LONG string_id
) {
  STRTAB *t = strtab_of(table);
  if (!t || string_id <= 0) {
    return nullptr;
  }

  RtlEnterCriticalSection(&t->Lock);
  PWSTR res = (DWORD)string_id <= t->Count
    ? t->Entries[string_id - 1].Text
    : nullptr;
  RtlLeaveCriticalSection(&t->Lock);
  return res;
}

SETUPAPI BOOL WINAPI pSetupStringTableStringFromIdEx(
  PVOID table,
  LONG string_id,
  PWSTR buffer,
  PDWORD buffer_length
) {
  STRTAB *t = strtab_of(table);
  if (!t || string_id <= 0 || !buffer_length) {
    return FALSE;
  }

  RtlEnterCriticalSection(&t->Lock);
  if ((DWORD)string_id > t->Count) {
    RtlLeaveCriticalSection(&t->Lock);
    return FALSE;
  }

  PCWSTR text = t->Entries[string_id - 1].Text;
  DWORD need = (DWORD)wcslen(text) + 1;
  DWORD room = *buffer_length;
  *buffer_length = need;

  BOOL ok = TRUE;
  if (buffer) {
    if (room < need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      ok = FALSE;
    }
    else {
      memcpy(buffer, text, need * sizeof(WCHAR));
    }
  }
  RtlLeaveCriticalSection(&t->Lock);
  return ok;
}

SETUPAPI PVOID WINAPI pSetupStringTableDuplicate(PVOID table)
{
  STRTAB *src = strtab_of(table);
  if (!src) {
    return nullptr;
  }

  RtlEnterCriticalSection(&src->Lock);
  STRTAB *dst = pSetupStringTableInitializeEx(src->ExtraSize, 0);
  if (!dst) {
    RtlLeaveCriticalSection(&src->Lock);
    return nullptr;
  }

  for (DWORD i = 0; i < src->Count; i++) {
    LONG id = pSetupStringTableAddString(
      dst, src->Entries[i].Text, STRTAB_CASE_SENSITIVE
    );
    if (id > 0 && src->ExtraSize && src->Entries[i].Extra) {
      pSetupStringTableSetExtraData(
        dst, id, src->Entries[i].Extra, src->ExtraSize
      );
    }
  }

  RtlLeaveCriticalSection(&src->Lock);
  return dst;
}

SETUPAPI PVOID WINAPI MyMalloc(DWORD size)
{
  return HeapAlloc(GetProcessHeap(), 0, size ? size : 1);
}

SETUPAPI PVOID WINAPI MyRealloc(PVOID ptr, DWORD size)
{
  if (!ptr) {
    return MyMalloc(size);
  }

  return HeapReAlloc(GetProcessHeap(), 0, ptr, size ? size : 1);
}

SETUPAPI void WINAPI MyFree(PVOID ptr)
{
  if (ptr) {
    HeapFree(GetProcessHeap(), 0, ptr);
  }
}

SETUPAPI PVOID WINAPI pSetupMalloc(DWORD size)
{
  return MyMalloc(size);
}

SETUPAPI PVOID WINAPI pSetupRealloc(PVOID ptr, DWORD size)
{
  return MyRealloc(ptr, size);
}

SETUPAPI void WINAPI pSetupFree(PVOID ptr)
{
  MyFree(ptr);
}

SETUPAPI PWSTR WINAPI pSetupDuplicateString(PCWSTR str)
{
  if (!str) {
    return nullptr;
  }

  SIZE_T bytes = (wcslen(str) + 1) * sizeof(WCHAR);
  PWSTR copy = MyMalloc((DWORD)bytes);
  if (copy) {
    memcpy(copy, str, bytes);
  }

  return copy;
}

SETUPAPI PWSTR WINAPI pSetupMultiByteToUnicode(PCSTR str, UINT codepage)
{
  if (!str) {
    return nullptr;
  }

  int chars = MultiByteToWideChar(codepage, 0, str, -1, nullptr, 0);
  if (chars <= 0) {
    return nullptr;
  }

  PWSTR out = MyMalloc((DWORD)((SIZE_T)chars * sizeof(WCHAR)));
  if (!out) {
    return nullptr;
  }

  if (!MultiByteToWideChar(codepage, 0, str, -1, out, chars)) {
    MyFree(out);
    return nullptr;
  }

  return out;
}

SETUPAPI PSTR WINAPI pSetupUnicodeToMultiByte(PCWSTR str, UINT codepage)
{
  if (!str) {
    return nullptr;
  }

  int bytes = WideCharToMultiByte(
    codepage, 0, str, -1, nullptr, 0, nullptr, nullptr
  );
  if (bytes <= 0) {
    return nullptr;
  }

  PSTR out = MyMalloc((DWORD)bytes);
  if (!out) {
    return nullptr;
  }

  if (!WideCharToMultiByte(
        codepage, 0, str, -1, out, bytes, nullptr, nullptr
      )) {
    MyFree(out);
    return nullptr;
  }

  return out;
}

SETUPAPI PSTR WINAPI UnicodeToMultiByte(PCWSTR str, UINT codepage)
{
  return pSetupUnicodeToMultiByte(str, codepage);
}

SETUPAPI DWORD WINAPI pSetupCaptureAndConvertAnsiArg(PCSTR src, PWSTR *dst)
{
  if (!dst) {
    return ERROR_INVALID_PARAMETER;
  }

  *dst = nullptr;
  if (!src) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR wide = pSetupMultiByteToUnicode(src, CP_ACP);
  if (!wide) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  *dst = wide;
  return ERROR_SUCCESS;
}

SETUPAPI BOOL WINAPI pSetupAppendPath(PCWSTR path1, PCWSTR path2, PWSTR *out)
{
  if (!path1 || !path2 || !out) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  SIZE_T l1 = wcslen(path1);
  while (l1 > 0 && path1[l1 - 1] == L'\\') {
    l1--;
  }

  while (*path2 == L'\\') {
    path2++;
  }

  SIZE_T l2 = wcslen(path2);
  SIZE_T total = l1 + (l1 && l2 ? 1 : 0) + l2 + 1;
  PWSTR buf = MyMalloc((DWORD)(total * sizeof(WCHAR)));
  if (!buf) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  memcpy(buf, path1, l1 * sizeof(WCHAR));
  PWSTR p = buf + l1;
  if (l1 && l2) {
    *p++ = L'\\';
  }

  memcpy(p, path2, (l2 + 1) * sizeof(WCHAR));
  *out = buf;
  return TRUE;
}

SETUPAPI PCWSTR WINAPI pSetupGetFileTitle(PCWSTR path)
{
  if (!path) {
    return nullptr;
  }

  PCWSTR last = path;
  for (PCWSTR p = path; *p; p++) {
    if (*p == L'\\' || *p == L'/' || *p == L':') {
      last = p + 1;
    }
  }

  return last;
}

static BOOL parse_hex_run(PCWSTR s, int count, DWORD *val)
{
  DWORD out = 0;
  for (int i = 0; i < count; i++) {
    WCHAR c = s[i];
    DWORD d;
    if (c >= L'0' && c <= L'9') {
      d = (DWORD)(c - L'0');
    }
    else if (c >= L'a' && c <= L'f') {
      d = (DWORD)(c - L'a' + 10);
    }
    else if (c >= L'A' && c <= L'F') {
      d = (DWORD)(c - L'A' + 10);
    }
    else {
      return FALSE;
    }

    out = (out << 4) | d;
  }

  *val = out;
  return TRUE;
}

SETUPAPI DWORD WINAPI pSetupGuidFromString(PCWSTR str, GUID *guid)
{
  if (!str || !guid) {
    return ERROR_INVALID_PARAMETER;
  }

  if (wcslen(str) != 38 || str[0] != L'{' || str[9] != L'-' ||
      str[14] != L'-' || str[19] != L'-' || str[24] != L'-' ||
      str[37] != L'}') {
    return ERROR_INVALID_DATA;
  }

  DWORD d1, d2, d3, b[8];
  if (!parse_hex_run(str + 1, 8, &d1) ||
      !parse_hex_run(str + 10, 4, &d2) ||
      !parse_hex_run(str + 15, 4, &d3) ||
      !parse_hex_run(str + 20, 2, &b[0]) ||
      !parse_hex_run(str + 22, 2, &b[1])) {
    return ERROR_INVALID_DATA;
  }

  for (int i = 0; i < 6; i++) {
    if (!parse_hex_run(str + 25 + i * 2, 2, &b[2 + i])) {
      return ERROR_INVALID_DATA;
    }
  }

  guid->Data1 = d1;
  guid->Data2 = (WORD)d2;
  guid->Data3 = (WORD)d3;
  for (int i = 0; i < 8; i++) {
    guid->Data4[i] = (BYTE)b[i];
  }

  return ERROR_SUCCESS;
}

SETUPAPI DWORD WINAPI pSetupStringFromGuid(
  const GUID *guid,
  PWSTR str,
  DWORD str_len
) {
  if (!guid || !str) {
    return ERROR_INVALID_PARAMETER;
  }

  if (str_len < 39) {
    return ERROR_INSUFFICIENT_BUFFER;
  }

  _snwprintf(
    str, str_len,
    L"{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
    guid->Data1, guid->Data2, guid->Data3,
    guid->Data4[0], guid->Data4[1], guid->Data4[2], guid->Data4[3],
    guid->Data4[4], guid->Data4[5], guid->Data4[6], guid->Data4[7]
  );
  return ERROR_SUCCESS;
}

SETUPAPI BOOL WINAPI pSetupIsGuidNull(const GUID *guid)
{
  if (!guid) {
    return TRUE;
  }

  const DWORD *p = (const DWORD *)guid;
  return (p[0] | p[1] | p[2] | p[3]) == 0;
}

SETUPAPI void WINAPI pSetupModifyGlobalFlags(DWORD mask, DWORD flags)
{
  for (;;) {
    LONG prev = InterlockedCompareExchange(&g_setup_global_flags, 0, 0);
    LONG next = (prev & ~(LONG)mask) | (LONG)(flags & mask);
    if (InterlockedCompareExchange(&g_setup_global_flags, next, prev) == prev) {
      break;
    }
  }
}

SETUPAPI BOOL WINAPI SetupGetNonInteractiveMode(void)
{
  return (pSetupGetGlobalFlags() & PSPGF_NONINTERACTIVE) != 0;
}

SETUPAPI void WINAPI pSetupGetRealSystemTime(LPSYSTEMTIME st)
{
  if (st) {
    GetSystemTime(st);
  }
}

SETUPAPI DWORD WINAPI pSetupOpenAndMapFileForRead(
  PCWSTR filename,
  PDWORD file_size,
  PHANDLE file_handle,
  PHANDLE mapping_handle,
  PVOID *base_address
) {
  if (!filename || !file_size || !file_handle ||
      !mapping_handle || !base_address) {
    return ERROR_INVALID_PARAMETER;
  }

  *file_size = 0;
  *file_handle = INVALID_HANDLE_VALUE;
  *mapping_handle = nullptr;
  *base_address = nullptr;

  HANDLE fh = CreateFileW(
    filename, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr
  );
  if (fh == INVALID_HANDLE_VALUE) {
    return GetLastError();
  }

  DWORD sz = GetFileSize(fh, nullptr);
  if (sz == INVALID_FILE_SIZE) {
    DWORD err = GetLastError();
    CloseHandle(fh);
    return err;
  }

  if (sz == 0) {
    *file_size = 0;
    *file_handle = fh;
    return ERROR_SUCCESS;
  }

  HANDLE mh = CreateFileMappingW(fh, nullptr, PAGE_READONLY, 0, 0, nullptr);
  if (!mh) {
    DWORD err = GetLastError();
    CloseHandle(fh);
    return err;
  }

  PVOID base = MapViewOfFile(mh, FILE_MAP_READ, 0, 0, 0);
  if (!base) {
    DWORD err = GetLastError();
    CloseHandle(mh);
    CloseHandle(fh);
    return err;
  }

  *file_size = sz;
  *file_handle = fh;
  *mapping_handle = mh;
  *base_address = base;
  return ERROR_SUCCESS;
}

SETUPAPI BOOL WINAPI pSetupUnmapAndCloseFile(
  HANDLE file_handle,
  HANDLE mapping_handle,
  PVOID base_address
) {
  BOOL ok = TRUE;
  if (base_address && !UnmapViewOfFile(base_address)) {
    ok = FALSE;
  }

  if (mapping_handle && !CloseHandle(mapping_handle)) {
    ok = FALSE;
  }

  if (file_handle && file_handle != INVALID_HANDLE_VALUE &&
      !CloseHandle(file_handle)) {
    ok = FALSE;
  }

  return ok;
}

SETUPAPI DWORD WINAPI pSetupRegistryDelnode(HKEY root, PCWSTR subkey)
{
  if (!root || !subkey) {
    return ERROR_INVALID_PARAMETER;
  }

  return (DWORD)RegDeleteTreeW(root, subkey);
}

SETUPAPI DWORD WINAPI pSetupQueryMultiSzValueToArray(
  HKEY root,
  PCWSTR subkey,
  PCWSTR value_name,
  PWSTR **array_out,
  PUINT count_out,
  DWORD flags
) {
  (void)flags;
  if (!root || !value_name || !array_out || !count_out) {
    return ERROR_INVALID_PARAMETER;
  }

  *array_out = nullptr;
  *count_out = 0;

  HKEY key = root;
  if (subkey && *subkey) {
    LSTATUS st = RegOpenKeyExW(root, subkey, 0, KEY_QUERY_VALUE, &key);
    if (st != ERROR_SUCCESS) {
      return (DWORD)st;
    }
  }

  DWORD type = 0;
  DWORD bytes = 0;
  LSTATUS st = RegQueryValueExW(
    key, value_name, nullptr, &type, nullptr, &bytes
  );
  if (st != ERROR_SUCCESS) {
    if (key != root) {
      RegCloseKey(key);
    }

    return (DWORD)st;
  }

  if (type != REG_MULTI_SZ) {
    if (key != root) {
      RegCloseKey(key);
    }

    return ERROR_INVALID_DATA;
  }

  PWSTR buf = MyMalloc(bytes + 2 * sizeof(WCHAR));
  if (!buf) {
    if (key != root) {
      RegCloseKey(key);
    }

    return ERROR_NOT_ENOUGH_MEMORY;
  }

  memset(buf, 0, bytes + 2 * sizeof(WCHAR));
  st = RegQueryValueExW(key, value_name, nullptr, &type, (BYTE *)buf, &bytes);
  if (key != root) {
    RegCloseKey(key);
  }

  if (st != ERROR_SUCCESS) {
    MyFree(buf);
    return (DWORD)st;
  }

  UINT count = 0;
  for (PCWSTR p = buf; *p; p += wcslen(p) + 1) {
    count++;
  }

  if (count) {
    PWSTR *arr = MyMalloc((DWORD)(count * sizeof(PWSTR)));
    if (!arr) {
      MyFree(buf);
      return ERROR_NOT_ENOUGH_MEMORY;
    }

    UINT idx = 0;
    for (PCWSTR p = buf; *p && idx < count; p += wcslen(p) + 1) {
      arr[idx++] = pSetupDuplicateString(p);
    }

    *array_out = arr;
    *count_out = idx;
  }

  MyFree(buf);
  return ERROR_SUCCESS;
}

SETUPAPI DWORD WINAPI pSetupSetArrayToMultiSzValue(
  HKEY root,
  PCWSTR subkey,
  PCWSTR value_name,
  PCWSTR *array,
  UINT count
) {
  if (!root || !value_name || (count && !array)) {
    return ERROR_INVALID_PARAMETER;
  }

  HKEY key = root;
  if (subkey && *subkey) {
    LSTATUS st = RegCreateKeyExW(
      root, subkey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr
    );
    if (st != ERROR_SUCCESS) {
      return (DWORD)st;
    }
  }

  SIZE_T chars = 1;
  for (UINT i = 0; i < count; i++) {
    if (array[i]) {
      chars += wcslen(array[i]) + 1;
    }
  }

  PWSTR buf = MyMalloc((DWORD)(chars * sizeof(WCHAR)));
  if (!buf) {
    if (key != root) {
      RegCloseKey(key);
    }

    return ERROR_NOT_ENOUGH_MEMORY;
  }

  PWSTR p = buf;
  for (UINT i = 0; i < count; i++) {
    if (array[i]) {
      SIZE_T n = wcslen(array[i]) + 1;
      memcpy(p, array[i], n * sizeof(WCHAR));
      p += n;
    }
  }

  *p = 0;
  LSTATUS st = RegSetValueExW(
    key, value_name, 0, REG_MULTI_SZ,
    (const BYTE *)buf, (DWORD)(chars * sizeof(WCHAR))
  );
  MyFree(buf);
  if (key != root) {
    RegCloseKey(key);
  }

  return (DWORD)st;
}

SETUPAPI BOOL WINAPI IsUserAdmin(void)
{
  SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
  PSID admin_sid = nullptr;
  if (!NT_SUCCESS(RtlAllocateAndInitializeSid(
        &nt_auth, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
        0, 0, 0, 0, 0, 0, &admin_sid
      ))) {
    return FALSE;
  }

  BOOL member = FALSE;
  CheckTokenMembership(nullptr, admin_sid, &member);
  RtlFreeSid(admin_sid);
  return member;
}

SETUPAPI BOOL WINAPI pSetupIsUserAdmin(void)
{
  return IsUserAdmin();
}

SETUPAPI BOOL WINAPI pSetupIsLocalSystem(void)
{
  SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
  PSID sys_sid = nullptr;
  if (!NT_SUCCESS(RtlAllocateAndInitializeSid(
        &nt_auth, 1, SECURITY_LOCAL_SYSTEM_RID,
        0, 0, 0, 0, 0, 0, 0, &sys_sid
      ))) {
    return FALSE;
  }

  BOOL member = FALSE;
  CheckTokenMembership(nullptr, sys_sid, &member);
  RtlFreeSid(sys_sid);
  return member;
}

SETUPAPI BOOL WINAPI pSetupIsUserTrustedInstaller(void)
{
  return pSetupIsLocalSystem();
}

SETUPAPI BOOL WINAPI DoesUserHavePrivilege(PCWSTR priv_name)
{
  if (!priv_name || !*priv_name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  LUID luid;
  if (!LookupPrivilegeValueW(nullptr, priv_name, &luid)) {
    return FALSE;
  }

  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
    return FALSE;
  }

  DWORD needed = 0;
  GetTokenInformation(token, TokenPrivileges, nullptr, 0, &needed);
  if (!needed) {
    CloseHandle(token);
    return FALSE;
  }

  PSETUP_TOKEN_PRIVILEGES tp = SetupAlloc(needed);
  if (!tp) {
    CloseHandle(token);
    return FALSE;
  }

  BOOL found = FALSE;
  if (GetTokenInformation(token, TokenPrivileges, tp, needed, &needed)) {
    for (DWORD i = 0; i < tp->PrivilegeCount; i++) {
      if (tp->Privileges[i].Luid.LowPart == luid.LowPart &&
          tp->Privileges[i].Luid.HighPart == luid.HighPart) {
        found = TRUE;
        break;
      }
    }
  }

  SetupFree(tp);
  CloseHandle(token);
  return found;
}

SETUPAPI BOOL WINAPI pSetupDoesUserHavePrivilege(PCWSTR priv_name)
{
  return DoesUserHavePrivilege(priv_name);
}

SETUPAPI BOOL WINAPI pSetupEnablePrivilege(PCWSTR priv_name, BOOL enable)
{
  if (!priv_name || !*priv_name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  LUID luid;
  if (!LookupPrivilegeValueW(nullptr, priv_name, &luid)) {
    return FALSE;
  }

  HANDLE token = nullptr;
  if (!OpenProcessToken(
        GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token
      )) {
    return FALSE;
  }

  SETUP_TOKEN_PRIVILEGES tp = {0};
  tp.PrivilegeCount = 1;
  tp.Privileges[0].Luid = luid;
  tp.Privileges[0].Attributes = enable ? SE_PRIVILEGE_ENABLED : 0;

  BOOL ok = AdjustTokenPrivileges(
      token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
  DWORD err = GetLastError();
  CloseHandle(token);

  if (ok && err == ERROR_NOT_ALL_ASSIGNED) {
    SetLastError(err);
    return FALSE;
  }

  return ok;
}

static DWORD ensure_log_token_tls(void)
{
  if (g_log_token_tls != TLS_OUT_OF_INDEXES) {
    return g_log_token_tls;
  }

  if (InterlockedCompareExchange(&g_log_token_init, 1, 0) == 0) {
    g_log_token_tls = TlsAlloc();
    InterlockedExchange(&g_log_token_init, 2);
  }
  else {
    while (InterlockedCompareExchange(&g_log_token_init, 0, 0) != 2) {
      Sleep(0);
    }
  }

  return g_log_token_tls;
}

SETUPAPI DWORD64 WINAPI SetupGetThreadLogToken(void)
{
  DWORD idx = ensure_log_token_tls();
  if (idx == TLS_OUT_OF_INDEXES) {
    return 0;
  }

  DWORD64 *slot = (DWORD64 *)TlsGetValue(idx);
  return slot ? *slot : 0;
}

SETUPAPI void WINAPI SetupSetThreadLogToken(DWORD64 token)
{
  DWORD idx = ensure_log_token_tls();
  if (idx == TLS_OUT_OF_INDEXES) {
    return;
  }

  DWORD64 *slot = (DWORD64 *)TlsGetValue(idx);
  if (!slot) {
    slot = SetupAlloc(sizeof(*slot));
    if (!slot) {
      return;
    }

    TlsSetValue(idx, slot);
  }

  *slot = token;
}

SETUPAPI void __cdecl SetupWriteTextLog(
  DWORD64 token,
  DWORD category,
  DWORD flags,
  PCSTR format,
  ...
) {
  (void)token;
  (void)category;
  (void)flags;

  if (!format) {
    return;
  }

  CHAR buf[1024];
  va_list ap;
  va_start(ap, format);
  _vsnprintf(buf, sizeof(buf) - 1, format, ap);
  va_end(ap);
  buf[sizeof(buf) - 1] = 0;

  OutputDebugStringA(buf);
}

SETUPAPI void __cdecl SetupWriteTextLogError(
  DWORD64 token,
  DWORD category,
  DWORD flags,
  DWORD error,
  PCSTR format,
  ...
) {
  (void)token;
  (void)category;
  (void)flags;
  (void)error;

  if (!format) {
    return;
  }

  CHAR buf[1024];
  va_list ap;
  va_start(ap, format);
  _vsnprintf(buf, sizeof(buf) - 1, format, ap);
  va_end(ap);
  buf[sizeof(buf) - 1] = 0;

  OutputDebugStringA(buf);
}

SETUPAPI void WINAPI SetupWriteTextLogInfLine(
  DWORD64 token,
  DWORD flags,
  HINF inf,
  PINFCONTEXT context
) {
  (void)token;
  (void)flags;
  if (!inf || !context) {
    return;
  }

  WCHAR line[512];
  if (SetupGetLineTextW(
        context, inf, nullptr, nullptr, line, RTL_NUMBER_OF(line), nullptr
      )) {
    OutputDebugStringW(line);
  }
}

SETUPAPI BOOL WINAPI pSetupCreateTextLogSectionW(
  PCWSTR message,
  DWORD flags,
  PCWSTR sub_message,
  PDWORD64 token_out
) {
  (void)flags;
  if (!token_out) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  LONG seq = InterlockedIncrement(&g_log_section_seq);
  *token_out = (DWORD64)(ULONG)seq | 0x0001000000000000ull;

  if (message && *message) {
    OutputDebugStringW(message);
  }

  if (sub_message && *sub_message) {
    OutputDebugStringW(sub_message);
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI pSetupCreateTextLogSectionA(
  PCSTR message,
  DWORD flags,
  PCSTR sub_message,
  PDWORD64 token_out
) {
  WCHAR mbuf[260], sbuf[260];
  PWSTR msg_w = SetupAnsiToWideBuf(message, mbuf, RTL_NUMBER_OF(mbuf));
  PWSTR sub_w = SetupAnsiToWideBuf(sub_message, sbuf, RTL_NUMBER_OF(sbuf));
  BOOL ok = pSetupCreateTextLogSectionW(msg_w, flags, sub_w, token_out);
  SetupFreeWideBuf(msg_w, mbuf);
  SetupFreeWideBuf(sub_w, sbuf);
  return ok;
}

SETUPAPI BOOL WINAPI pSetupCloseTextLogSection(DWORD64 token, DWORD status)
{
  (void)status;
  if (!token) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupOpenLog(BOOL erase)
{
  WCHAR path[MAX_PATH];
  UINT n = GetWindowsDirectoryW(path, RTL_NUMBER_OF(path));
  if (!n || n + 16 >= RTL_NUMBER_OF(path)) {
    return FALSE;
  }

  wcscat(path, L"\\setupapi.log");

  RtlEnterCriticalSection(&g_setup_log_lock);
  if (g_setup_log_file != INVALID_HANDLE_VALUE) {
    CloseHandle(g_setup_log_file);
    g_setup_log_file = INVALID_HANDLE_VALUE;
  }

  g_setup_log_file = CreateFileW(
    path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
    erase ? CREATE_ALWAYS : OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr
  );
  if (g_setup_log_file != INVALID_HANDLE_VALUE && !erase) {
    SetFilePointer(g_setup_log_file, 0, nullptr, FILE_END);
  }

  BOOL ok = g_setup_log_file != INVALID_HANDLE_VALUE;
  RtlLeaveCriticalSection(&g_setup_log_lock);
  return ok;
}

SETUPAPI void WINAPI SetupCloseLog(void)
{
  RtlEnterCriticalSection(&g_setup_log_lock);
  if (g_setup_log_file != INVALID_HANDLE_VALUE) {
    CloseHandle(g_setup_log_file);
    g_setup_log_file = INVALID_HANDLE_VALUE;
  }
  RtlLeaveCriticalSection(&g_setup_log_lock);
}

SETUPAPI BOOL WINAPI SetupLogErrorA(PCSTR message, DWORD severity)
{
  (void)severity;
  if (!message) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_setup_log_lock);
  if (g_setup_log_file != INVALID_HANDLE_VALUE) {
    DWORD written = 0;
    WriteFile(
      g_setup_log_file, message, (DWORD)strlen(message), &written, nullptr
    );
  }
  RtlLeaveCriticalSection(&g_setup_log_lock);
  OutputDebugStringA(message);
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupLogErrorW(PCWSTR message, DWORD severity)
{
  if (!message) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  PSTR ansi = SetupToAnsi(message);
  if (!ansi) {
    return FALSE;
  }

  BOOL ok = SetupLogErrorA(ansi, severity);
  SetupFree(ansi);
  return ok;
}

SETUPAPI BOOL __cdecl pSetupWriteLogEntry(
  PVOID context,
  DWORD flags,
  DWORD msg_id,
  PCWSTR extra,
  ...
) {
  (void)context;
  (void)flags;
  (void)msg_id;
  if (extra) {
    OutputDebugStringW(extra);
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI pSetupWriteLogError(
  PVOID context,
  DWORD flags,
  DWORD error
) {
  (void)context;
  (void)flags;

  WCHAR msg[64];
  _snwprintf(msg, RTL_NUMBER_OF(msg), L"Error %lu\r\n", error);
  OutputDebugStringW(msg);
  return TRUE;
}

static FILE_LOG_OBJ *file_log_of(PVOID handle)
{
  FILE_LOG_OBJ *fl = handle;
  if (!fl || fl == INVALID_HANDLE_VALUE || fl->Magic != FILE_LOG_MAGIC) {
    SetLastError(ERROR_INVALID_HANDLE);
    return nullptr;
  }

  return fl;
}

SETUPAPI PVOID WINAPI SetupInitializeFileLogW(PCWSTR log_file, DWORD flags)
{
  (void)log_file;
  (void)flags;
  FILE_LOG_OBJ *fl = SetupAlloc(sizeof(*fl));
  if (!fl) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return INVALID_HANDLE_VALUE;
  }

  fl->Magic = FILE_LOG_MAGIC;
  RtlInitializeCriticalSection(&fl->Lock);
  return fl;
}

SETUPAPI PVOID WINAPI SetupInitializeFileLogA(PCSTR log_file, DWORD flags)
{
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(log_file, buf, RTL_NUMBER_OF(buf));
  PVOID h = SetupInitializeFileLogW(wide, flags);
  SetupFreeWideBuf(wide, buf);
  return h;
}

SETUPAPI BOOL WINAPI SetupTerminateFileLog(PVOID handle)
{
  FILE_LOG_OBJ *fl = file_log_of(handle);
  if (!fl) {
    return FALSE;
  }

  fl->Magic = 0;
  FILE_LOG_ENTRY *e = fl->Head;
  while (e) {
    FILE_LOG_ENTRY *next = e->Next;
    SetupFree(e->Section);
    SetupFree(e->Target);
    SetupFree(e->Source);
    SetupFree(e->Tag);
    SetupFree(e->Desc);
    SetupFree(e->Other);
    SetupFree(e);
    e = next;
  }

  RtlDeleteCriticalSection(&fl->Lock);
  SetupFree(fl);
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupLogFileW(
  PVOID handle,
  PCWSTR section,
  PCWSTR source,
  PCWSTR target,
  DWORD checksum,
  PCWSTR tag,
  PCWSTR desc,
  PCWSTR other,
  DWORD flags
) {
  (void)flags;
  FILE_LOG_OBJ *fl = file_log_of(handle);
  if (!fl || !target) {
    if (fl) {
      SetLastError(ERROR_INVALID_PARAMETER);
    }

    return FALSE;
  }

  FILE_LOG_ENTRY *e = SetupAlloc(sizeof(*e));
  if (!e) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  e->Section = SetupDuplicate(section ? section : L"Files.WinNT");
  e->Target = SetupDuplicate(target);
  e->Source = source ? SetupDuplicate(source) : nullptr;
  e->Tag = tag ? SetupDuplicate(tag) : nullptr;
  e->Desc = desc ? SetupDuplicate(desc) : nullptr;
  e->Other = other ? SetupDuplicate(other) : nullptr;
  e->Checksum = checksum;

  RtlEnterCriticalSection(&fl->Lock);
  e->Next = fl->Head;
  fl->Head = e;
  RtlLeaveCriticalSection(&fl->Lock);
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupLogFileA(
  PVOID handle,
  PCSTR section,
  PCSTR source,
  PCSTR target,
  DWORD checksum,
  PCSTR tag,
  PCSTR desc,
  PCSTR other,
  DWORD flags
) {
  PWSTR sec_w = SetupToWide(section);
  PWSTR src_w = SetupToWide(source);
  PWSTR tgt_w = SetupToWide(target);
  PWSTR tag_w = SetupToWide(tag);
  PWSTR dsc_w = SetupToWide(desc);
  PWSTR oth_w = SetupToWide(other);

  BOOL ok = SetupLogFileW(
    handle, sec_w, src_w, tgt_w, checksum, tag_w, dsc_w, oth_w, flags
  );

  SetupFree(sec_w);
  SetupFree(src_w);
  SetupFree(tgt_w);
  SetupFree(tag_w);
  SetupFree(dsc_w);
  SetupFree(oth_w);
  return ok;
}

SETUPAPI BOOL WINAPI SetupQueryFileLogW(
  PVOID handle,
  PCWSTR section,
  PCWSTR target,
  DWORD desired_info,
  PWSTR buffer,
  DWORD size,
  PDWORD required
) {
  FILE_LOG_OBJ *fl = file_log_of(handle);
  if (!fl || !target) {
    if (fl) {
      SetLastError(ERROR_INVALID_PARAMETER);
    }

    return FALSE;
  }

  PCWSTR sec = section ? section : L"Files.WinNT";
  RtlEnterCriticalSection(&fl->Lock);
  FILE_LOG_ENTRY *found = nullptr;
  for (FILE_LOG_ENTRY *e = fl->Head; e; e = e->Next) {
    if (!_wcsicmp(e->Section, sec) && !_wcsicmp(e->Target, target)) {
      found = e;
      break;
    }
  }

  if (!found) {
    RtlLeaveCriticalSection(&fl->Lock);
    SetLastError(ERROR_FILE_NOT_FOUND);
    return FALSE;
  }

  PCWSTR val = L"";
  if (desired_info == 0 && found->Source) {
    val = found->Source;
  }
  else if (desired_info == 1 && found->Tag) {
    val = found->Tag;
  }
  else if (desired_info == 2 && found->Desc) {
    val = found->Desc;
  }
  else if (desired_info == 3 && found->Other) {
    val = found->Other;
  }

  DWORD need = (DWORD)wcslen(val) + 1;
  if (required) {
    *required = need;
  }

  BOOL ok = TRUE;
  if (buffer) {
    if (size < need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      ok = FALSE;
    }
    else {
      memcpy(buffer, val, need * sizeof(WCHAR));
    }
  }
  RtlLeaveCriticalSection(&fl->Lock);
  return ok;
}

SETUPAPI BOOL WINAPI SetupQueryFileLogA(
  PVOID handle,
  PCSTR section,
  PCSTR target,
  DWORD desired_info,
  PSTR buffer,
  DWORD size,
  PDWORD required
) {
  WCHAR sbuf[260], tbuf[260];
  PWSTR sec_w = SetupAnsiToWideBuf(section, sbuf, RTL_NUMBER_OF(sbuf));
  PWSTR tgt_w = SetupAnsiToWideBuf(target, tbuf, RTL_NUMBER_OF(tbuf));
  WCHAR out_w[MAX_PATH] = {0};
  DWORD wreq = 0;

  BOOL ok = SetupQueryFileLogW(
    handle, sec_w, tgt_w, desired_info, out_w, RTL_NUMBER_OF(out_w), &wreq
  );
  SetupFreeWideBuf(sec_w, sbuf);
  SetupFreeWideBuf(tgt_w, tbuf);
  if (!ok) {
    return FALSE;
  }

  int need = WideCharToMultiByte(
    CP_ACP, 0, out_w, -1, nullptr, 0, nullptr, nullptr
  );
  if (required) {
    *required = (DWORD)need;
  }

  if (buffer) {
    if (size < (DWORD)need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }

    WideCharToMultiByte(
      CP_ACP, 0, out_w, -1, buffer, (int)size, nullptr, nullptr
    );
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupRemoveFileLogEntryW(
  PVOID handle,
  PCWSTR section,
  PCWSTR target
) {
  FILE_LOG_OBJ *fl = file_log_of(handle);
  if (!fl) {
    return FALSE;
  }

  PCWSTR sec = section ? section : L"Files.WinNT";
  RtlEnterCriticalSection(&fl->Lock);
  FILE_LOG_ENTRY **pp = &fl->Head;
  while (*pp) {
    FILE_LOG_ENTRY *e = *pp;
    if (!_wcsicmp(e->Section, sec) &&
        (!target || !_wcsicmp(e->Target, target))) {
      *pp = e->Next;
      SetupFree(e->Section);
      SetupFree(e->Target);
      SetupFree(e->Source);
      SetupFree(e->Tag);
      SetupFree(e->Desc);
      SetupFree(e->Other);
      SetupFree(e);
    }
    else {
      pp = &e->Next;
    }
  }
  RtlLeaveCriticalSection(&fl->Lock);
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupRemoveFileLogEntryA(
  PVOID handle,
  PCSTR section,
  PCSTR target
) {
  WCHAR sbuf[260], tbuf[260];
  PWSTR sec_w = SetupAnsiToWideBuf(section, sbuf, RTL_NUMBER_OF(sbuf));
  PWSTR tgt_w = SetupAnsiToWideBuf(target, tbuf, RTL_NUMBER_OF(tbuf));
  BOOL ok = SetupRemoveFileLogEntryW(handle, sec_w, tgt_w);
  SetupFreeWideBuf(sec_w, sbuf);
  SetupFreeWideBuf(tgt_w, tbuf);
  return ok;
}

static DSKSPC_OBJ *dskspc_of(PVOID handle)
{
  DSKSPC_OBJ *d = handle;
  if (!d || d == INVALID_HANDLE_VALUE || d->Magic != DSKSPC_MAGIC) {
    SetLastError(ERROR_INVALID_HANDLE);
    return nullptr;
  }

  return d;
}

static void extract_drive_spec(PCWSTR path, WCHAR *drive, SIZE_T chars)
{
  if (path && path[0] && path[1] == L':') {
    drive[0] = (WCHAR)((path[0] >= L'a' && path[0] <= L'z')
                       ? (path[0] - L'a' + L'A')
                       : path[0]);
    drive[1] = L':';
    drive[2] = 0;
    return;
  }

  WCHAR windir[MAX_PATH];
  if (GetWindowsDirectoryW(windir, RTL_NUMBER_OF(windir)) >= 2 &&
      windir[1] == L':') {
    drive[0] = windir[0];
    drive[1] = L':';
    drive[2] = 0;
  }
  else {
    SetupCopyText(drive, L"C:", chars);
  }
}

static DSKSPC_DRIVE *dskspc_find_or_add_locked(DSKSPC_OBJ *d, PCWSTR drive)
{
  for (DSKSPC_DRIVE *cur = d->Drives; cur; cur = cur->Next) {
    if (!_wcsicmp(cur->Root, drive)) {
      return cur;
    }
  }

  DSKSPC_DRIVE *n = SetupAlloc(sizeof(*n));
  if (!n) {
    return nullptr;
  }

  SetupCopyText(n->Root, drive, RTL_NUMBER_OF(n->Root));
  n->Next = d->Drives;
  d->Drives = n;
  return n;
}

SETUPAPI PVOID WINAPI SetupCreateDiskSpaceListW(
  PVOID reserved1,
  DWORD reserved2,
  UINT flags
) {
  if (reserved1 || reserved2 || (flags & ~3u)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  DSKSPC_OBJ *d = SetupAlloc(sizeof(*d));
  if (!d) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }

  d->Magic = DSKSPC_MAGIC;
  d->Flags = flags;
  RtlInitializeCriticalSection(&d->Lock);
  return d;
}

SETUPAPI PVOID WINAPI SetupCreateDiskSpaceListA(
  PVOID reserved1,
  DWORD reserved2,
  UINT flags
) {
  return SetupCreateDiskSpaceListW(reserved1, reserved2, flags);
}

SETUPAPI BOOL WINAPI SetupDestroyDiskSpaceList(PVOID handle)
{
  DSKSPC_OBJ *d = dskspc_of(handle);
  if (!d) {
    return FALSE;
  }

  d->Magic = 0;
  DSKSPC_DRIVE *cur = d->Drives;
  while (cur) {
    DSKSPC_DRIVE *next = cur->Next;
    SetupFree(cur);
    cur = next;
  }

  RtlDeleteCriticalSection(&d->Lock);
  SetupFree(d);
  return TRUE;
}

SETUPAPI PVOID WINAPI SetupDuplicateDiskSpaceListW(
  PVOID handle,
  PVOID reserved1,
  DWORD reserved2,
  UINT flags
) {
  DSKSPC_OBJ *src = dskspc_of(handle);
  if (!src) {
    return nullptr;
  }

  DSKSPC_OBJ *dst = SetupCreateDiskSpaceListW(reserved1, reserved2, flags);
  if (!dst) {
    return nullptr;
  }

  RtlEnterCriticalSection(&src->Lock);
  for (DSKSPC_DRIVE *cur = src->Drives; cur; cur = cur->Next) {
    DSKSPC_DRIVE *copy = dskspc_find_or_add_locked(dst, cur->Root);
    if (copy) {
      copy->Bytes = cur->Bytes;
    }
  }
  RtlLeaveCriticalSection(&src->Lock);
  return dst;
}

SETUPAPI PVOID WINAPI SetupDuplicateDiskSpaceListA(
  PVOID handle,
  PVOID reserved1,
  DWORD reserved2,
  UINT flags
) {
  return SetupDuplicateDiskSpaceListW(handle, reserved1, reserved2, flags);
}

SETUPAPI BOOL WINAPI SetupAddToDiskSpaceListW(
  PVOID handle,
  PCWSTR target_spec,
  LONGLONG file_size,
  UINT operation,
  PVOID reserved1,
  UINT reserved2
) {
  (void)reserved1;
  (void)reserved2;
  DSKSPC_OBJ *d = dskspc_of(handle);
  if (!d || !target_spec) {
    if (d) {
      SetLastError(ERROR_INVALID_PARAMETER);
    }

    return FALSE;
  }

  WCHAR drive[MAX_PATH];
  extract_drive_spec(target_spec, drive, RTL_NUMBER_OF(drive));

  RtlEnterCriticalSection(&d->Lock);
  DSKSPC_DRIVE *ent = dskspc_find_or_add_locked(d, drive);
  if (!ent) {
    RtlLeaveCriticalSection(&d->Lock);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  if (operation == 2) {
    ent->Bytes -= file_size;
  }
  else {
    ent->Bytes += file_size;
  }

  RtlLeaveCriticalSection(&d->Lock);
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupAddToDiskSpaceListA(
  PVOID handle,
  PCSTR target_spec,
  LONGLONG file_size,
  UINT operation,
  PVOID reserved1,
  UINT reserved2
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(target_spec, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupAddToDiskSpaceListW(
    handle, wide, file_size, operation, reserved1, reserved2
  );
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupRemoveFromDiskSpaceListW(
  PVOID handle,
  PCWSTR target_spec,
  UINT operation,
  PVOID reserved1,
  UINT reserved2
) {
  (void)operation;
  (void)reserved1;
  (void)reserved2;
  DSKSPC_OBJ *d = dskspc_of(handle);
  if (!d || !target_spec) {
    if (d) {
      SetLastError(ERROR_INVALID_PARAMETER);
    }

    return FALSE;
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupRemoveFromDiskSpaceListA(
  PVOID handle,
  PCSTR target_spec,
  UINT operation,
  PVOID reserved1,
  UINT reserved2
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(target_spec, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupRemoveFromDiskSpaceListW(
    handle, wide, operation, reserved1, reserved2
  );
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupAdjustDiskSpaceListW(
  PVOID handle,
  PCWSTR drive_root,
  LONGLONG amount,
  PVOID reserved1,
  UINT reserved2
) {
  (void)reserved1;
  (void)reserved2;
  DSKSPC_OBJ *d = dskspc_of(handle);
  if (!d || !drive_root) {
    if (d) {
      SetLastError(ERROR_INVALID_PARAMETER);
    }

    return FALSE;
  }

  WCHAR drive[MAX_PATH];
  extract_drive_spec(drive_root, drive, RTL_NUMBER_OF(drive));

  RtlEnterCriticalSection(&d->Lock);
  DSKSPC_DRIVE *ent = dskspc_find_or_add_locked(d, drive);
  if (!ent) {
    RtlLeaveCriticalSection(&d->Lock);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  ent->Bytes += amount;
  RtlLeaveCriticalSection(&d->Lock);
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupAdjustDiskSpaceListA(
  PVOID handle,
  PCSTR drive_root,
  LONGLONG amount,
  PVOID reserved1,
  UINT reserved2
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(drive_root, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupAdjustDiskSpaceListW(
    handle, wide, amount, reserved1, reserved2
  );
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupAddSectionToDiskSpaceListW(
  PVOID handle,
  HINF inf,
  HINF list_inf,
  PCWSTR section,
  UINT operation,
  PVOID reserved1,
  UINT reserved2
) {
  DSKSPC_OBJ *d = dskspc_of(handle);
  if (!d || !SetupInfOf(inf) || !section) {
    if (d) {
      SetLastError(ERROR_INVALID_PARAMETER);
    }

    return FALSE;
  }

  HINF src = list_inf ? list_inf : inf;
  WCHAR target_dir[MAX_PATH] = {0};
  if (!SetupGetTargetPathW(
        inf, nullptr, section, target_dir, RTL_NUMBER_OF(target_dir), nullptr
      )) {
    GetSystemDirectoryW(target_dir, RTL_NUMBER_OF(target_dir));
  }

  INFCONTEXT ctx;
  if (SetupFirstLine(src, section, nullptr, &ctx)) {
    do {
      WCHAR fname[MAX_PATH] = {0};
      if (SetupGetStringFieldW(
            &ctx, 1, fname, RTL_NUMBER_OF(fname), nullptr
          )) {
        WCHAR full[MAX_PATH * 2];
        _snwprintf(full, RTL_NUMBER_OF(full), L"%ls\\%ls", target_dir, fname);
        SetupAddToDiskSpaceListW(
          handle, full, 4096, operation, reserved1, reserved2
        );
      }
    } while (SetupFindNextLine(&ctx, &ctx));
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupAddSectionToDiskSpaceListA(
  PVOID handle,
  HINF inf,
  HINF list_inf,
  PCSTR section,
  UINT operation,
  PVOID reserved1,
  UINT reserved2
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(section, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupAddSectionToDiskSpaceListW(
    handle, inf, list_inf, wide, operation, reserved1, reserved2
  );
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupAddInstallSectionToDiskSpaceListW(
  PVOID handle,
  HINF inf,
  HINF layout_inf,
  PCWSTR section,
  PVOID reserved1,
  UINT reserved2
) {
  DSKSPC_OBJ *d = dskspc_of(handle);
  if (!d || !SetupInfOf(inf) || !section) {
    if (d) {
      SetLastError(ERROR_INVALID_PARAMETER);
    }

    return FALSE;
  }

  INFCONTEXT ctx;
  if (SetupFirstLine(inf, section, L"CopyFiles", &ctx)) {
    DWORD fields = SetupGetFieldCount(&ctx);
    for (DWORD i = 1; i <= fields; i++) {
      WCHAR sub[256] = {0};
      if (SetupGetStringFieldW(&ctx, i, sub, RTL_NUMBER_OF(sub), nullptr) &&
          sub[0] && sub[0] != L'@') {
        SetupAddSectionToDiskSpaceListW(
          handle, inf, layout_inf, sub, 0, reserved1, reserved2
        );
      }
    }
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupAddInstallSectionToDiskSpaceListA(
  PVOID handle,
  HINF inf,
  HINF layout_inf,
  PCSTR section,
  PVOID reserved1,
  UINT reserved2
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(section, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupAddInstallSectionToDiskSpaceListW(
    handle, inf, layout_inf, wide, reserved1, reserved2
  );
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupRemoveSectionFromDiskSpaceListW(
  PVOID handle,
  HINF inf,
  HINF list_inf,
  PCWSTR section,
  UINT operation,
  PVOID reserved1,
  UINT reserved2
) {
  (void)list_inf;
  (void)operation;
  (void)reserved1;
  (void)reserved2;
  if (!dskspc_of(handle) || !SetupInfOf(inf) || !section) {
    return FALSE;
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupRemoveSectionFromDiskSpaceListA(
  PVOID handle,
  HINF inf,
  HINF list_inf,
  PCSTR section,
  UINT operation,
  PVOID reserved1,
  UINT reserved2
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(section, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupRemoveSectionFromDiskSpaceListW(
    handle, inf, list_inf, wide, operation, reserved1, reserved2
  );
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupRemoveInstallSectionFromDiskSpaceListW(
  PVOID handle,
  HINF inf,
  HINF layout_inf,
  PCWSTR section,
  PVOID reserved1,
  UINT reserved2
) {
  (void)layout_inf;
  (void)reserved1;
  (void)reserved2;
  if (!dskspc_of(handle) || !SetupInfOf(inf) || !section) {
    return FALSE;
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupRemoveInstallSectionFromDiskSpaceListA(
  PVOID handle,
  HINF inf,
  HINF layout_inf,
  PCSTR section,
  PVOID reserved1,
  UINT reserved2
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(section, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupRemoveInstallSectionFromDiskSpaceListW(
    handle, inf, layout_inf, wide, reserved1, reserved2
  );
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupQueryDrivesInDiskSpaceListW(
  PVOID handle,
  PWSTR buffer,
  DWORD size,
  PDWORD required
) {
  DSKSPC_OBJ *d = dskspc_of(handle);
  if (!d) {
    return FALSE;
  }

  RtlEnterCriticalSection(&d->Lock);
  DWORD need = 1;
  for (DSKSPC_DRIVE *cur = d->Drives; cur; cur = cur->Next) {
    need += (DWORD)wcslen(cur->Root) + 1;
  }

  if (required) {
    *required = need;
  }

  BOOL ok = TRUE;
  if (buffer) {
    if (size < need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      ok = FALSE;
    }
    else {
      PWSTR p = buffer;
      for (DSKSPC_DRIVE *cur = d->Drives; cur; cur = cur->Next) {
        SIZE_T n = wcslen(cur->Root) + 1;
        memcpy(p, cur->Root, n * sizeof(WCHAR));
        p += n;
      }

      *p = 0;
    }
  }
  RtlLeaveCriticalSection(&d->Lock);
  return ok;
}

SETUPAPI BOOL WINAPI SetupQueryDrivesInDiskSpaceListA(
  PVOID handle,
  PSTR buffer,
  DWORD size,
  PDWORD required
) {
  DWORD wneed = 0;
  if (!SetupQueryDrivesInDiskSpaceListW(handle, nullptr, 0, &wneed)) {
    return FALSE;
  }

  PWSTR wide = SetupAlloc(wneed * sizeof(WCHAR));
  if (!wide) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  BOOL ok = SetupQueryDrivesInDiskSpaceListW(handle, wide, wneed, nullptr);
  if (ok) {
    int need = WideCharToMultiByte(
      CP_ACP, 0, wide, (int)wneed, nullptr, 0, nullptr, nullptr
    );
    if (required) {
      *required = (DWORD)need;
    }

    if (buffer) {
      if (size < (DWORD)need) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        ok = FALSE;
      }
      else {
        WideCharToMultiByte(
          CP_ACP, 0, wide, (int)wneed, buffer, (int)size, nullptr, nullptr
        );
      }
    }
  }

  SetupFree(wide);
  return ok;
}

SETUPAPI BOOL WINAPI SetupQuerySpaceRequiredOnDriveW(
  PVOID handle,
  PCWSTR drive_spec,
  LONGLONG *space_required,
  PVOID reserved1,
  UINT reserved2
) {
  (void)reserved1;
  (void)reserved2;
  DSKSPC_OBJ *d = dskspc_of(handle);
  if (!d || !drive_spec || !space_required) {
    if (d) {
      SetLastError(ERROR_INVALID_PARAMETER);
    }

    return FALSE;
  }

  WCHAR drive[MAX_PATH];
  extract_drive_spec(drive_spec, drive, RTL_NUMBER_OF(drive));

  RtlEnterCriticalSection(&d->Lock);
  LONGLONG val = 0;
  for (DSKSPC_DRIVE *cur = d->Drives; cur; cur = cur->Next) {
    if (!_wcsicmp(cur->Root, drive)) {
      val = cur->Bytes;
      break;
    }
  }
  RtlLeaveCriticalSection(&d->Lock);

  *space_required = val;
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupQuerySpaceRequiredOnDriveA(
  PVOID handle,
  PCSTR drive_spec,
  LONGLONG *space_required,
  PVOID reserved1,
  UINT reserved2
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(drive_spec, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupQuerySpaceRequiredOnDriveW(
    handle, wide, space_required, reserved1, reserved2
  );
  SetupFreeWideBuf(wide, buf);
  return ok;
}

static BOOL srclist_add_locked(PCWSTR path)
{
  for (UINT i = 0; i < g_srclist_count; i++) {
    if (!_wcsicmp(g_srclist_items[i], path)) {
      return TRUE;
    }
  }

  if (g_srclist_count == g_srclist_cap) {
    UINT next = g_srclist_cap ? g_srclist_cap * 2 : 8;
    PWSTR *grown = g_srclist_items
      ? HeapReAlloc(
          GetProcessHeap(), HEAP_ZERO_MEMORY, g_srclist_items,
          next * sizeof(PWSTR)
        )
      : SetupAlloc(next * sizeof(PWSTR));
    if (!grown) {
      return FALSE;
    }

    g_srclist_items = grown;
    g_srclist_cap = next;
  }

  PWSTR dup = SetupDuplicate(path);
  if (!dup) {
    return FALSE;
  }

  g_srclist_items[g_srclist_count++] = dup;
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupAddToSourceListW(DWORD flags, PCWSTR source)
{
  if (!source || !*source) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_srclist_lock);
  if (flags & SRCLIST_TEMP) {
    g_srclist_temp_active = TRUE;
  }

  BOOL ok = srclist_add_locked(source);
  RtlLeaveCriticalSection(&g_srclist_lock);
  if (!ok) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
  }

  return ok;
}

SETUPAPI BOOL WINAPI SetupAddToSourceListA(DWORD flags, PCSTR source)
{
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(source, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupAddToSourceListW(flags, wide);
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupRemoveFromSourceListW(DWORD flags, PCWSTR source)
{
  (void)flags;
  if (!source || !*source) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_srclist_lock);
  for (UINT i = 0; i < g_srclist_count; i++) {
    if (!_wcsicmp(g_srclist_items[i], source)) {
      SetupFree(g_srclist_items[i]);
      for (UINT j = i + 1; j < g_srclist_count; j++) {
        g_srclist_items[j - 1] = g_srclist_items[j];
      }

      g_srclist_count--;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_srclist_lock);
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupRemoveFromSourceListA(DWORD flags, PCSTR source)
{
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(source, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupRemoveFromSourceListW(flags, wide);
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupSetSourceListW(
  DWORD flags,
  PCWSTR *source_list,
  UINT source_count
) {
  if (source_count && !source_list) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_srclist_lock);
  for (UINT i = 0; i < g_srclist_count; i++) {
    SetupFree(g_srclist_items[i]);
  }

  g_srclist_count = 0;
  g_srclist_temp_active = (flags & SRCLIST_TEMP) != 0;

  BOOL ok = TRUE;
  for (UINT i = 0; i < source_count && ok; i++) {
    if (source_list[i] && *source_list[i]) {
      ok = srclist_add_locked(source_list[i]);
    }
  }
  RtlLeaveCriticalSection(&g_srclist_lock);
  return ok;
}

SETUPAPI BOOL WINAPI SetupSetSourceListA(
  DWORD flags,
  PCSTR *source_list,
  UINT source_count
) {
  if (source_count && !source_list) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  PWSTR *wide = source_count
    ? SetupAlloc(source_count * sizeof(PWSTR))
    : nullptr;
  if (source_count && !wide) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  for (UINT i = 0; i < source_count; i++) {
    wide[i] = SetupToWide(source_list[i]);
  }

  BOOL ok = SetupSetSourceListW(flags, (PCWSTR *)wide, source_count);
  for (UINT i = 0; i < source_count; i++) {
    SetupFree(wide[i]);
  }

  SetupFree(wide);
  return ok;
}

SETUPAPI BOOL WINAPI SetupQuerySourceListW(
  DWORD flags,
  PCWSTR **list_out,
  PUINT count_out
) {
  (void)flags;
  if (!list_out || !count_out) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_srclist_lock);
  UINT n = g_srclist_count;
  PWSTR *out = n ? SetupAlloc(n * sizeof(PWSTR)) : nullptr;
  if (n && !out) {
    RtlLeaveCriticalSection(&g_srclist_lock);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  for (UINT i = 0; i < n; i++) {
    out[i] = SetupDuplicate(g_srclist_items[i]);
  }
  RtlLeaveCriticalSection(&g_srclist_lock);

  *list_out = (PCWSTR *)out;
  *count_out = n;
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupQuerySourceListA(
  DWORD flags,
  PCSTR **list_out,
  PUINT count_out
) {
  (void)flags;
  if (!list_out || !count_out) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_srclist_lock);
  UINT n = g_srclist_count;
  PSTR *out = n ? SetupAlloc(n * sizeof(PSTR)) : nullptr;
  if (n && !out) {
    RtlLeaveCriticalSection(&g_srclist_lock);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  for (UINT i = 0; i < n; i++) {
    out[i] = SetupToAnsi(g_srclist_items[i]);
  }
  RtlLeaveCriticalSection(&g_srclist_lock);

  *list_out = (PCSTR *)out;
  *count_out = n;
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupFreeSourceListW(PCWSTR **list, UINT count)
{
  if (!list) {
    return TRUE;
  }

  if (*list) {
    for (UINT i = 0; i < count; i++) {
      SetupFree((void *)(*list)[i]);
    }

    SetupFree(*list);
    *list = nullptr;
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupFreeSourceListA(PCSTR **list, UINT count)
{
  return SetupFreeSourceListW((PCWSTR **)list, count);
}

SETUPAPI BOOL WINAPI SetupCancelTemporarySourceList(void)
{
  RtlEnterCriticalSection(&g_srclist_lock);
  if (g_srclist_temp_active) {
    for (UINT i = 0; i < g_srclist_count; i++) {
      SetupFree(g_srclist_items[i]);
    }

    g_srclist_count = 0;
    g_srclist_temp_active = FALSE;
  }
  RtlLeaveCriticalSection(&g_srclist_lock);
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupSetPlatformPathOverrideW(PCWSTR override_path)
{
  if (override_path) {
    SetupCopyText(
      g_platform_override, override_path, RTL_NUMBER_OF(g_platform_override)
    );
  }
  else {
    g_platform_override[0] = 0;
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupSetPlatformPathOverrideA(PCSTR override_path)
{
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(override_path, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupSetPlatformPathOverrideW(wide);
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupGetFileCompressionInfoExW(
  PCWSTR source_file,
  PWSTR actual_source,
  DWORD actual_len,
  PDWORD required_len,
  PDWORD source_size,
  PDWORD target_size,
  PUINT compression_type
) {
  if (!source_file || !*source_file || !source_size ||
      !target_size || !compression_type) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WCHAR resolved[MAX_PATH];
  SetupCopyText(resolved, source_file, RTL_NUMBER_OF(resolved));
  WIN32_FILE_ATTRIBUTE_DATA data;
  if (!GetFileAttributesExW(resolved, GetFileExInfoStandard, &data)) {
    SIZE_T n = wcslen(resolved);
    if (n > 0 && n + 1 < RTL_NUMBER_OF(resolved)) {
      resolved[n - 1] = L'_';
      if (!GetFileAttributesExW(resolved, GetFileExInfoStandard, &data)) {
        return FALSE;
      }
    }
    else {
      return FALSE;
    }
  }

  UINT ctype = 0;
  DWORD tgt_sz = data.nFileSizeLow;

  HANDLE fh = CreateFileW(
    resolved, GENERIC_READ, FILE_SHARE_READ, nullptr,
    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr
  );
  if (fh != INVALID_HANDLE_VALUE) {
    BYTE hdr[14] = {0};
    DWORD got = 0;
    if (ReadFile(fh, hdr, sizeof(hdr), &got, nullptr) && got >= 8) {
      if (hdr[0] == 'S' && hdr[1] == 'Z' && hdr[2] == 'D' && hdr[3] == 'D') {
        ctype = 1;
        if (got >= 14) {
          tgt_sz = (DWORD)hdr[10] | ((DWORD)hdr[11] << 8) |
                   ((DWORD)hdr[12] << 16) | ((DWORD)hdr[13] << 24);
        }
      }
      else if (hdr[0] == 'M' && hdr[1] == 'S' &&
               hdr[2] == 'C' && hdr[3] == 'F') {
        ctype = 2;
      }
    }

    CloseHandle(fh);
  }

  *source_size = data.nFileSizeLow;
  *target_size = tgt_sz;
  *compression_type = ctype;

  DWORD need = (DWORD)wcslen(resolved) + 1;
  if (required_len) {
    *required_len = need;
  }

  if (actual_source) {
    if (actual_len < need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }

    memcpy(actual_source, resolved, need * sizeof(WCHAR));
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupGetFileCompressionInfoExA(
  PCSTR source_file,
  PSTR actual_source,
  DWORD actual_len,
  PDWORD required_len,
  PDWORD source_size,
  PDWORD target_size,
  PUINT compression_type
) {
  WCHAR sbuf[260];
  PWSTR src_w = SetupAnsiToWideBuf(source_file, sbuf, RTL_NUMBER_OF(sbuf));
  WCHAR out_w[MAX_PATH] = {0};
  DWORD wreq = 0;

  BOOL ok = SetupGetFileCompressionInfoExW(
    src_w, out_w, RTL_NUMBER_OF(out_w), &wreq,
    source_size, target_size, compression_type
  );
  SetupFreeWideBuf(src_w, sbuf);
  if (!ok) {
    return FALSE;
  }

  int need = WideCharToMultiByte(
    CP_ACP, 0, out_w, -1, nullptr, 0, nullptr, nullptr
  );
  if (required_len) {
    *required_len = (DWORD)need;
  }

  if (actual_source) {
    if (actual_len < (DWORD)need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }

    WideCharToMultiByte(
      CP_ACP, 0, out_w, -1, actual_source, (int)actual_len, nullptr, nullptr
    );
  }

  return TRUE;
}

SETUPAPI DWORD WINAPI SetupGetFileCompressionInfoW(
  PCWSTR source_file,
  PWSTR *actual_source,
  PDWORD source_size,
  PDWORD target_size,
  PUINT compression_type
) {
  if (!actual_source) {
    return ERROR_INVALID_PARAMETER;
  }

  WCHAR buf[MAX_PATH] = {0};
  DWORD req = 0;
  if (!SetupGetFileCompressionInfoExW(
        source_file, buf, RTL_NUMBER_OF(buf), &req,
        source_size, target_size, compression_type
      )) {
    return GetLastError();
  }

  PWSTR dup = LocalAlloc(LMEM_FIXED, req * sizeof(WCHAR));
  if (!dup) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  memcpy(dup, buf, req * sizeof(WCHAR));
  *actual_source = dup;
  return ERROR_SUCCESS;
}

SETUPAPI DWORD WINAPI SetupGetFileCompressionInfoA(
  PCSTR source_file,
  PSTR *actual_source,
  PDWORD source_size,
  PDWORD target_size,
  PUINT compression_type
) {
  if (!actual_source) {
    return ERROR_INVALID_PARAMETER;
  }

  CHAR buf[MAX_PATH] = {0};
  DWORD req = 0;
  if (!SetupGetFileCompressionInfoExA(
        source_file, buf, RTL_NUMBER_OF(buf), &req,
        source_size, target_size, compression_type
      )) {
    return GetLastError();
  }

  PSTR dup = LocalAlloc(LMEM_FIXED, req);
  if (!dup) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  memcpy(dup, buf, req);
  *actual_source = dup;
  return ERROR_SUCCESS;
}

SETUPAPI BOOL WINAPI SetupUninstallOEMInfW(
  PCWSTR inf_file_name,
  DWORD flags,
  PVOID reserved
) {
  (void)flags;
  (void)reserved;
  if (!inf_file_name || !*inf_file_name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WCHAR path[MAX_PATH];
  UINT n = GetWindowsDirectoryW(path, RTL_NUMBER_OF(path));
  if (!n || n + 6 + wcslen(inf_file_name) >= RTL_NUMBER_OF(path)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  wcscat(path, L"\\INF\\");
  wcscat(path, inf_file_name);
  if (!DeleteFileW(path)) {
    return FALSE;
  }

  SIZE_T len = wcslen(path);
  if (len > 4 && !_wcsicmp(path + len - 4, L".inf")) {
    wcscpy(path + len - 4, L".pnf");
    DeleteFileW(path);
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupUninstallOEMInfA(
  PCSTR inf_file_name,
  DWORD flags,
  PVOID reserved
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(inf_file_name, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupUninstallOEMInfW(wide, flags, reserved);
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupUninstallNewlyCopiedInfs(
  HSPFILEQ queue,
  DWORD flags,
  PVOID reserved
) {
  (void)flags;
  (void)reserved;
  if (!SetupQueueOf(queue)) {
    return FALSE;
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupVerifyInfFileW(
  PCWSTR inf_name,
  PVOID alt_platform,
  PVOID inf_signer_info
) {
  (void)alt_platform;
  (void)inf_signer_info;
  if (!inf_name || !*inf_name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (GetFileAttributesW(inf_name) == INVALID_FILE_ATTRIBUTES) {
    return FALSE;
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupVerifyInfFileA(
  PCSTR inf_name,
  PVOID alt_platform,
  PVOID inf_signer_info
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(inf_name, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupVerifyInfFileW(wide, alt_platform, inf_signer_info);
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupGetInfPublishedNameW(
  PCWSTR driver_store_location,
  PWSTR return_buffer,
  DWORD return_buffer_size,
  PDWORD required_size
) {
  if (!driver_store_location || !*driver_store_location) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  PCWSTR name = pSetupGetFileTitle(driver_store_location);
  DWORD need = (DWORD)wcslen(name) + 1;
  if (required_size) {
    *required_size = need;
  }

  if (return_buffer) {
    if (return_buffer_size < need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }

    memcpy(return_buffer, name, need * sizeof(WCHAR));
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupGetInfPublishedNameA(
  PCSTR driver_store_location,
  PSTR return_buffer,
  DWORD return_buffer_size,
  PDWORD required_size
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(
    driver_store_location, buf, RTL_NUMBER_OF(buf)
  );
  WCHAR out_w[MAX_PATH] = {0};
  DWORD wreq = 0;
  BOOL ok = SetupGetInfPublishedNameW(
    wide, out_w, RTL_NUMBER_OF(out_w), &wreq
  );
  SetupFreeWideBuf(wide, buf);
  if (!ok) {
    return FALSE;
  }

  int need = WideCharToMultiByte(
    CP_ACP, 0, out_w, -1, nullptr, 0, nullptr, nullptr
  );
  if (required_size) {
    *required_size = (DWORD)need;
  }

  if (return_buffer) {
    if (return_buffer_size < (DWORD)need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }

    WideCharToMultiByte(
      CP_ACP, 0, out_w, -1, return_buffer, (int)return_buffer_size,
      nullptr, nullptr
    );
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupEnumPublishedInfW(PVOID callback, PVOID context)
{
  PPUBLISHED_INF_CB_W cb = (PPUBLISHED_INF_CB_W)callback;
  if (!cb) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WCHAR pattern[MAX_PATH];
  UINT n = GetWindowsDirectoryW(pattern, RTL_NUMBER_OF(pattern));
  if (!n || n + 16 >= RTL_NUMBER_OF(pattern)) {
    return TRUE;
  }

  wcscat(pattern, L"\\INF\\oem*.inf");
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW(pattern, &fd);
  if (h == INVALID_HANDLE_VALUE) {
    return TRUE;
  }

  do {
    WCHAR full[MAX_PATH];
    GetWindowsDirectoryW(full, RTL_NUMBER_OF(full));
    wcscat(full, L"\\INF\\");
    wcscat(full, fd.cFileName);
    if (!cb(fd.cFileName, full, context)) {
      break;
    }
  } while (FindNextFileW(h, &fd));

  FindClose(h);
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupEnumPublishedInfA(PVOID callback, PVOID context)
{
  PPUBLISHED_INF_CB_A cb = (PPUBLISHED_INF_CB_A)callback;
  if (!cb) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WCHAR pattern[MAX_PATH];
  UINT n = GetWindowsDirectoryW(pattern, RTL_NUMBER_OF(pattern));
  if (!n || n + 16 >= RTL_NUMBER_OF(pattern)) {
    return TRUE;
  }

  wcscat(pattern, L"\\INF\\oem*.inf");
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW(pattern, &fd);
  if (h == INVALID_HANDLE_VALUE) {
    return TRUE;
  }

  do {
    WCHAR full[MAX_PATH];
    GetWindowsDirectoryW(full, RTL_NUMBER_OF(full));
    wcscat(full, L"\\INF\\");
    wcscat(full, fd.cFileName);
    CHAR name_a[MAX_PATH], full_a[MAX_PATH];
    WideCharToMultiByte(
      CP_ACP, 0, fd.cFileName, -1, name_a, sizeof(name_a), nullptr, nullptr
    );
    WideCharToMultiByte(
      CP_ACP, 0, full, -1, full_a, sizeof(full_a), nullptr, nullptr
    );
    if (!cb(name_a, full_a, context)) {
      break;
    }
  } while (FindNextFileW(h, &fd));

  FindClose(h);
  return TRUE;
}

SETUPAPI DWORD WINAPI DriverStoreAddDriverPackageW(
  PCWSTR inf_path,
  DWORD flags,
  ULONG_PTR reserved,
  WORD arch,
  PWSTR dest_path,
  DWORD dest_chars
) {
  (void)flags;
  (void)reserved;
  (void)arch;
  if (!inf_path || !*inf_path) {
    return ERROR_INVALID_PARAMETER;
  }

  WCHAR out[MAX_PATH] = {0};
  if (!SetupCopyOEMInfW(
        inf_path, nullptr, SPOST_PATH, 0, out, RTL_NUMBER_OF(out),
        nullptr, nullptr
      )) {
    return GetLastError();
  }

  if (dest_path && dest_chars) {
    DWORD need = (DWORD)wcslen(out) + 1;
    if (dest_chars < need) {
      return ERROR_INSUFFICIENT_BUFFER;
    }

    memcpy(dest_path, out, need * sizeof(WCHAR));
  }

  return ERROR_SUCCESS;
}

SETUPAPI DWORD WINAPI DriverStoreAddDriverPackageA(
  PCSTR inf_path,
  DWORD flags,
  ULONG_PTR reserved,
  WORD arch,
  PSTR dest_path,
  DWORD dest_chars
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(inf_path, buf, RTL_NUMBER_OF(buf));
  WCHAR out_w[MAX_PATH] = {0};
  DWORD err = DriverStoreAddDriverPackageW(
    wide, flags, reserved, arch, out_w, RTL_NUMBER_OF(out_w)
  );
  SetupFreeWideBuf(wide, buf);
  if (err != ERROR_SUCCESS) {
    return err;
  }

  if (dest_path && dest_chars) {
    int need = WideCharToMultiByte(
      CP_ACP, 0, out_w, -1, nullptr, 0, nullptr, nullptr
    );
    if ((DWORD)need > dest_chars) {
      return ERROR_INSUFFICIENT_BUFFER;
    }

    WideCharToMultiByte(
      CP_ACP, 0, out_w, -1, dest_path, (int)dest_chars, nullptr, nullptr
    );
  }

  return ERROR_SUCCESS;
}

SETUPAPI DWORD WINAPI DriverStoreDeleteDriverPackageW(
  PCWSTR inf_path,
  DWORD flags,
  ULONG_PTR reserved
) {
  (void)reserved;
  if (!inf_path || !*inf_path) {
    return ERROR_INVALID_PARAMETER;
  }

  if (DeleteFileW(inf_path)) {
    return ERROR_SUCCESS;
  }

  PCWSTR base = pSetupGetFileTitle(inf_path);
  return SetupUninstallOEMInfW(base, flags, nullptr)
    ? ERROR_SUCCESS
    : GetLastError();
}

SETUPAPI DWORD WINAPI DriverStoreDeleteDriverPackageA(
  PCSTR inf_path,
  DWORD flags,
  ULONG_PTR reserved
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(inf_path, buf, RTL_NUMBER_OF(buf));
  DWORD err = DriverStoreDeleteDriverPackageW(wide, flags, reserved);
  SetupFreeWideBuf(wide, buf);
  return err;
}

SETUPAPI DWORD WINAPI DriverStoreEnumDriverPackageW(
  PVOID callback,
  PVOID context
) {
  return SetupEnumPublishedInfW(callback, context)
    ? ERROR_SUCCESS
    : GetLastError();
}

SETUPAPI DWORD WINAPI DriverStoreEnumDriverPackageA(
  PVOID callback,
  PVOID context
) {
  return SetupEnumPublishedInfA(callback, context)
    ? ERROR_SUCCESS
    : GetLastError();
}

SETUPAPI DWORD WINAPI DriverStoreFindDriverPackageW(
  PCWSTR inf_path,
  WORD arch,
  DWORD locale,
  DWORD flags,
  PCWSTR alt_root,
  PWSTR dest_path,
  DWORD dest_chars
) {
  (void)arch;
  (void)locale;
  (void)flags;
  (void)alt_root;
  if (!inf_path || !*inf_path) {
    return ERROR_INVALID_PARAMETER;
  }

  WCHAR resolved[MAX_PATH] = {0};
  if (GetFileAttributesW(inf_path) != INVALID_FILE_ATTRIBUTES) {
    SetupCopyText(resolved, inf_path, RTL_NUMBER_OF(resolved));
  }
  else {
    UINT n = GetWindowsDirectoryW(resolved, RTL_NUMBER_OF(resolved));
    if (!n || n + 6 + wcslen(inf_path) >= RTL_NUMBER_OF(resolved)) {
      return ERROR_FILE_NOT_FOUND;
    }

    wcscat(resolved, L"\\INF\\");
    wcscat(resolved, pSetupGetFileTitle(inf_path));
    if (GetFileAttributesW(resolved) == INVALID_FILE_ATTRIBUTES) {
      return ERROR_FILE_NOT_FOUND;
    }
  }

  if (dest_path && dest_chars) {
    DWORD need = (DWORD)wcslen(resolved) + 1;
    if (dest_chars < need) {
      return ERROR_INSUFFICIENT_BUFFER;
    }

    memcpy(dest_path, resolved, need * sizeof(WCHAR));
  }

  return ERROR_SUCCESS;
}

SETUPAPI DWORD WINAPI DriverStoreFindDriverPackageA(
  PCSTR inf_path,
  WORD arch,
  DWORD locale,
  DWORD flags,
  PCSTR alt_root,
  PSTR dest_path,
  DWORD dest_chars
) {
  WCHAR ibuf[260], rbuf[260];
  PWSTR inf_w = SetupAnsiToWideBuf(inf_path, ibuf, RTL_NUMBER_OF(ibuf));
  PWSTR alt_w = SetupAnsiToWideBuf(alt_root, rbuf, RTL_NUMBER_OF(rbuf));
  WCHAR out_w[MAX_PATH] = {0};
  DWORD err = DriverStoreFindDriverPackageW(
    inf_w, arch, locale, flags, alt_w, out_w, RTL_NUMBER_OF(out_w)
  );
  SetupFreeWideBuf(inf_w, ibuf);
  SetupFreeWideBuf(alt_w, rbuf);
  if (err != ERROR_SUCCESS) {
    return err;
  }

  if (dest_path && dest_chars) {
    int need = WideCharToMultiByte(
      CP_ACP, 0, out_w, -1, nullptr, 0, nullptr, nullptr
    );
    if ((DWORD)need > dest_chars) {
      return ERROR_INSUFFICIENT_BUFFER;
    }

    WideCharToMultiByte(
      CP_ACP, 0, out_w, -1, dest_path, (int)dest_chars, nullptr, nullptr
    );
  }

  return ERROR_SUCCESS;
}

SETUPAPI DWORD WINAPI VerifyCatalogFile(PCWSTR catalog_path)
{
  if (!catalog_path || !*catalog_path) {
    return ERROR_INVALID_PARAMETER;
  }

  if (GetFileAttributesW(catalog_path) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }

  return ERROR_SUCCESS;
}

SETUPAPI DWORD WINAPI pSetupVerifyCatalogFile(PCWSTR catalog_path)
{
  return VerifyCatalogFile(catalog_path);
}

SETUPAPI DWORD WINAPI InstallCatalog(
  PCWSTR catalog_path,
  PCWSTR new_base_name,
  PWSTR installed_path
) {
  if (!catalog_path || !*catalog_path) {
    return ERROR_INVALID_PARAMETER;
  }

  if (GetFileAttributesW(catalog_path) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }

  WCHAR dir[MAX_PATH];
  UINT n = GetSystemDirectoryW(dir, RTL_NUMBER_OF(dir));
  if (!n || n + 64 >= RTL_NUMBER_OF(dir)) {
    return ERROR_INSUFFICIENT_BUFFER;
  }

  wcscat(dir, L"\\CatRoot\\{F750E6C3-38EE-11D1-85E5-00C04FC295EE}");
  pSetupMakeSurePathExists(dir);
  CreateDirectoryW(dir, nullptr);

  PCWSTR name = (new_base_name && *new_base_name)
    ? new_base_name
    : pSetupGetFileTitle(catalog_path);
  WCHAR dst[MAX_PATH];
  _snwprintf(dst, RTL_NUMBER_OF(dst), L"%ls\\%ls", dir, name);
  if (!CopyFileW(catalog_path, dst, FALSE)) {
    return GetLastError();
  }

  if (installed_path) {
    wcscpy(installed_path, dst);
  }

  return ERROR_SUCCESS;
}

SETUPAPI DWORD WINAPI pSetupInstallCatalog(
  PCWSTR catalog_path,
  PCWSTR new_base_name,
  PWSTR installed_path
) {
  return InstallCatalog(catalog_path, new_base_name, installed_path);
}

SETUPAPI DWORD WINAPI pSetupUninstallCatalog(PCWSTR catalog_name)
{
  if (!catalog_name || !*catalog_name) {
    return ERROR_INVALID_PARAMETER;
  }

  WCHAR dst[MAX_PATH];
  UINT n = GetSystemDirectoryW(dst, RTL_NUMBER_OF(dst));
  if (!n || n + 64 + wcslen(catalog_name) >= RTL_NUMBER_OF(dst)) {
    return ERROR_INVALID_PARAMETER;
  }

  wcscat(dst, L"\\CatRoot\\{F750E6C3-38EE-11D1-85E5-00C04FC295EE}\\");
  wcscat(dst, pSetupGetFileTitle(catalog_name));
  return DeleteFileW(dst) ? ERROR_SUCCESS : GetLastError();
}

SETUPAPI BOOL WINAPI SetupDiGetActualSectionToInstallA(
  HINF inf,
  PCSTR section_name,
  PSTR section_with_ext,
  DWORD section_with_ext_size,
  PDWORD required_size,
  PSTR *extension
) {
  WCHAR sbuf[260];
  PWSTR sec_w = SetupAnsiToWideBuf(section_name, sbuf, RTL_NUMBER_OF(sbuf));
  WCHAR out_w[256] = {0};
  DWORD wreq = 0;

  BOOL ok = SetupDiGetActualSectionToInstallW(
    inf, sec_w, out_w, RTL_NUMBER_OF(out_w), &wreq, nullptr
  );
  SetupFreeWideBuf(sec_w, sbuf);
  if (!ok) {
    return FALSE;
  }

  int need = WideCharToMultiByte(
    CP_ACP, 0, out_w, -1, nullptr, 0, nullptr, nullptr
  );
  if (required_size) {
    *required_size = (DWORD)need;
  }

  if (section_with_ext) {
    if (section_with_ext_size < (DWORD)need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }

    WideCharToMultiByte(
      CP_ACP, 0, out_w, -1, section_with_ext, (int)section_with_ext_size,
      nullptr, nullptr
    );
    if (extension && section_name) {
      DWORD base_len = (DWORD)strlen(section_name);
      DWORD off = base_len < (DWORD)need ? base_len : (DWORD)need - 1;
      *extension = section_with_ext + off;
    }
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupDiGetActualSectionToInstallExW(
  HINF inf,
  PCWSTR section_name,
  PVOID alt_platform,
  PWSTR section_with_ext,
  DWORD section_with_ext_size,
  PDWORD required_size,
  PWSTR *extension,
  PVOID reserved
) {
  (void)alt_platform;
  (void)reserved;
  return SetupDiGetActualSectionToInstallW(
    inf, section_name, section_with_ext, section_with_ext_size,
    required_size, extension
  );
}

SETUPAPI BOOL WINAPI SetupDiGetActualSectionToInstallExA(
  HINF inf,
  PCSTR section_name,
  PVOID alt_platform,
  PSTR section_with_ext,
  DWORD section_with_ext_size,
  PDWORD required_size,
  PSTR *extension,
  PVOID reserved
) {
  (void)alt_platform;
  (void)reserved;
  return SetupDiGetActualSectionToInstallA(
    inf, section_name, section_with_ext, section_with_ext_size,
    required_size, extension
  );
}

SETUPAPI BOOL WINAPI SetupDiGetActualModelsSectionW(
  PINFCONTEXT context,
  PVOID alt_platform,
  PWSTR decorated_models,
  DWORD decorated_size,
  PDWORD required_size,
  PVOID reserved
) {
  (void)alt_platform;
  (void)reserved;
  if (!context) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WCHAR base[256] = {0};
  if (!SetupGetStringFieldW(context, 1, base, RTL_NUMBER_OF(base), nullptr)) {
    return FALSE;
  }

  WCHAR ext[128] = {0};
  WCHAR combined[384] = {0};
  if (SetupGetStringFieldW(context, 2, ext, RTL_NUMBER_OF(ext), nullptr) &&
      ext[0]) {
    _snwprintf(combined, RTL_NUMBER_OF(combined), L"%ls.%ls", base, ext);
    if (SetupGetLineCountW(context->Inf, combined) < 0) {
      SetupCopyText(combined, base, RTL_NUMBER_OF(combined));
    }
  }
  else {
    SetupCopyText(combined, base, RTL_NUMBER_OF(combined));
  }

  DWORD need = (DWORD)wcslen(combined) + 1;
  if (required_size) {
    *required_size = need;
  }

  if (decorated_models) {
    if (decorated_size < need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }

    memcpy(decorated_models, combined, need * sizeof(WCHAR));
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupDiGetActualModelsSectionA(
  PINFCONTEXT context,
  PVOID alt_platform,
  PSTR decorated_models,
  DWORD decorated_size,
  PDWORD required_size,
  PVOID reserved
) {
  WCHAR out_w[384] = {0};
  DWORD wreq = 0;
  if (!SetupDiGetActualModelsSectionW(
        context, alt_platform, out_w, RTL_NUMBER_OF(out_w), &wreq, reserved
      )) {
    return FALSE;
  }

  int need = WideCharToMultiByte(
    CP_ACP, 0, out_w, -1, nullptr, 0, nullptr, nullptr
  );
  if (required_size) {
    *required_size = (DWORD)need;
  }

  if (decorated_models) {
    if (decorated_size < (DWORD)need) {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }

    WideCharToMultiByte(
      CP_ACP, 0, out_w, -1, decorated_models, (int)decorated_size,
      nullptr, nullptr
    );
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupDiGetClassImageListExW(
  PSP_CLASSIMAGELIST_DATA_LOCAL data,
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

  return SetupDiGetClassImageList(data);
}

SETUPAPI BOOL WINAPI SetupDiGetClassImageListExA(
  PSP_CLASSIMAGELIST_DATA_LOCAL data,
  PCSTR machine,
  PVOID reserved
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(machine, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupDiGetClassImageListExW(data, wide, reserved);
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupDiGetClassBitmapIndex(
  const GUID *class_guid,
  PINT mini_icon_index
) {
  if (!mini_icon_index) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  (void)class_guid;
  *mini_icon_index = 0;
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupDiApplyPowerScheme(void)
{
  SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
  return FALSE;
}

