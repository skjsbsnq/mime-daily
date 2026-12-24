#include <mime/win32/winbase.h>
#include <mime/win32/winnls.h>
#include <rtl.h>
#include <stdarg.h>
#ifndef WINAPIV
#define WINAPIV
#endif

#define RAS_ERR_BUFFER_TOO_SMALL 603u
#define RAS_ERR_WRONG_INFO_SPECIFIED 604u
#define RAS_ERR_CANNOT_SET_PORT_INFO 605u
#define RAS_ERR_PORT_NOT_CONNECTED 606u
#define RAS_ERR_DEVICE_DOES_NOT_EXIST 608u
#define RAS_ERR_DEVICETYPE_DOES_NOT_EXIST 609u
#define RAS_ERR_BUFFER_INVALID 610u
#define RAS_ERR_CANNOT_OPEN_PHONEBOOK 621u
#define RAS_ERR_CANNOT_LOAD_PHONEBOOK 622u
#define RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY 623u
#define RAS_ERR_CANNOT_WRITE_PHONEBOOK 624u
#define RAS_ERR_CORRUPT_PHONEBOOK 625u
#define RAS_ERR_USER_DISCONNECTION 631u
#define RAS_ERR_INVALID_SIZE 632u
#define RAS_ERR_UNKNOWN 635u
#define RAS_ERR_NO_RESPONSES 660u
#define RAS_ERR_NO_CONNECTION 668u
#define RAS_ERR_BAD_PHONE_NUMBER 679u
#define RAS_ERR_NO_DIALTONE 680u
#define RAS_ERR_AUTHENTICATION_FAILURE 691u
#define RAS_ERR_INVALID_ENTRY_NAME 710u
#define RAS_ERR_PPP_NO_PROTOCOLS 720u
#define RAS_ERR_PROTOCOL_NOT_CONFIGURED 731u
#define RAS_ERR_SCRIPT_SYNTAX 734u
#define RAS_ERR_NO_EAPTLS_CERT 798u
#define RAS_ERR_INVALID_HANDLE 6u
#define RAS_ERR_INVALID_FLAG 1004u

#define RASCN_Connection 0x00000001u
#define RASCN_Disconnection 0x00000002u
#define RASCN_BandwidthAdded 0x00000004u
#define RASCN_BandwidthRemoved 0x00000008u
#define RASCN_Dormant 0x00000010u
#define RASCN_ReConnection 0x00000020u
#define RASCN_VALID_MASK 0x0000002Fu

#define RASCS_OpenPort 0u
#define RASCS_Connected 0x2000u
#define RASCS_Disconnected 0x2001u

#define RASP_Amb 0x10000u
#define RASP_PppNbf 0x803Fu
#define RASP_PppIpx 0x802Bu
#define RASP_PppIp 0x8021u
#define RASP_PppIpv6 0x8057u
#define RASP_PppCcp 0x80FDu
#define RASP_PppLcp 0xC021u
#define RASP_Slip 0x20000u

#define RAS_CM_UserName 0x00000001u
#define RAS_CM_Password 0x00000002u
#define RAS_CM_Domain 0x00000004u

#define RAS_MAX_CONNS 64u
#define RAS_MAX_ENTRIES 64u
#define RAS_MAX_SUBENTRIES 4u
#define RAS_MAX_NOTIFIES 64u
#define RAS_MAX_ENTRY_NOTIFIES 32u
#define RAS_MAX_AUTODIAL 32u
#define RAS_MAX_AUTODIAL_ENTRIES 4u
#define RAS_MAX_AUTODIAL_LOCS 16u
#define RAS_MAX_AUTODIAL_PARAMS 8u
#define RAS_MAX_SCRIPTS 16u
#define RAS_MAX_TOASTS 16u
#define RAS_MAX_PROXIES 16u

#define RAS_HANDLE_TAG 0x52410000u
#define RAS_HANDLE_SLOT_MASK 0x3Fu
#define RAS_PORT_TAG 0x50540000u
#define RAS_NOTIFY_TAG 0x4E540000u
#define RAS_SCRIPT_TAG 0x53430000u

#define PBK_MAGIC_FILE 0x464B4250u
#define PBK_MAGIC_ENTRY 0x454B4250u
#define PBK_MAGIC_LINK 0x4C4B4250u
#define PBK_MAGIC_PHONE 0x504B4250u
#define PBK_MAGIC_PORT 0x524B4250u
#define DDM_MAGIC_CTX 0x434D4444u

#define PBDT_None 0u
#define PBDT_Modem 1u
#define PBDT_Isdn 2u
#define PBDT_X25 3u
#define PBDT_Pad 4u
#define PBDT_Switch 5u
#define PBDT_Serial 6u
#define PBDT_Parallel 7u
#define PBDT_Pptp 8u
#define PBDT_Atm 9u
#define PBDT_L2tp 10u
#define PBDT_Irda 11u
#define PBDT_Pppoe 12u
#define PBDT_Sstp 13u
#define PBDT_Ikev2 14u
#define PBDT_Vpn 15u
#define PBDT_Other 16u

#define RDT_Modem 0x00000001u
#define RDT_X25 0x00000002u
#define RDT_Isdn 0x00000003u
#define RDT_Serial 0x00000004u
#define RDT_FrameRelay 0x00000005u
#define RDT_Atm 0x00000006u
#define RDT_Sonet 0x00000007u
#define RDT_Sw56 0x00000008u
#define RDT_Tunnel_Pptp 0x00010009u
#define RDT_Tunnel_L2tp 0x00020009u
#define RDT_Tunnel_Sstp 0x00040009u
#define RDT_Tunnel_Ikev2 0x00080009u
#define RDT_Irda 0x0000000Au
#define RDT_Parallel 0x0000000Bu
#define RDT_PPPoE 0x0000000Du
#define RDT_Direct 0x00000010u

typedef struct RAS_STATS_LOCAL {
  DWORD dwSize;
  DWORD dwBytesXmited;
  DWORD dwBytesRcved;
  DWORD dwFramesXmited;
  DWORD dwFramesRcved;
  DWORD dwCrcErr;
  DWORD dwTimeoutErr;
  DWORD dwAlignmentErr;
  DWORD dwHardwareOverrunErr;
  DWORD dwFramingErr;
  DWORD dwBufferOverrunErr;
  DWORD dwCompressionRatioIn;
  DWORD dwCompressionRatioOut;
  DWORD dwBps;
  DWORD dwConnectDuration;
} RAS_STATS_LOCAL;

typedef struct RASCONNSTATUSW_LOCAL {
  DWORD dwSize;
  DWORD rasconnstate;
  DWORD dwError;
  WCHAR szDeviceType[17];
  WCHAR szDeviceName[129];
} RASCONNSTATUSW_LOCAL;

typedef struct RASCONNSTATUSA_LOCAL {
  DWORD dwSize;
  DWORD rasconnstate;
  DWORD dwError;
  CHAR szDeviceType[17];
  CHAR szDeviceName[129];
} RASCONNSTATUSA_LOCAL;

typedef struct RASENTRYNAMEW_LOCAL {
  DWORD dwSize;
  WCHAR szEntryName[257];
} RASENTRYNAMEW_LOCAL;

typedef struct RASENTRYNAMEA_LOCAL {
  DWORD dwSize;
  CHAR szEntryName[257];
} RASENTRYNAMEA_LOCAL;

typedef struct RASDEVINFOW_LOCAL {
  DWORD dwSize;
  WCHAR szDeviceType[17];
  WCHAR szDeviceName[129];
} RASDEVINFOW_LOCAL;

typedef struct RASDEVINFOA_LOCAL {
  DWORD dwSize;
  CHAR szDeviceType[17];
  CHAR szDeviceName[129];
} RASDEVINFOA_LOCAL;

typedef struct RASDIALPARAMSW_LOCAL {
  DWORD dwSize;
  WCHAR szEntryName[257];
  WCHAR szPhoneNumber[129];
  WCHAR szCallbackNumber[129];
  WCHAR szUserName[257];
  WCHAR szPassword[257];
  WCHAR szDomain[16];
} RASDIALPARAMSW_LOCAL;

typedef struct RASDIALPARAMSA_LOCAL {
  DWORD dwSize;
  CHAR szEntryName[257];
  CHAR szPhoneNumber[129];
  CHAR szCallbackNumber[129];
  CHAR szUserName[257];
  CHAR szPassword[257];
  CHAR szDomain[16];
} RASDIALPARAMSA_LOCAL;

typedef struct RASCREDENTIALSW_LOCAL {
  DWORD dwSize;
  DWORD dwMask;
  WCHAR szUserName[257];
  WCHAR szPassword[257];
  WCHAR szDomain[16];
} RASCREDENTIALSW_LOCAL;

typedef struct RASCREDENTIALSA_LOCAL {
  DWORD dwSize;
  DWORD dwMask;
  CHAR szUserName[257];
  CHAR szPassword[257];
  CHAR szDomain[16];
} RASCREDENTIALSA_LOCAL;

typedef struct RASPPPIPW_LOCAL {
  DWORD dwSize;
  DWORD dwError;
  WCHAR szIpAddress[16];
  WCHAR szServerIpAddress[16];
} RASPPPIPW_LOCAL;

typedef struct RASPPPIPA_LOCAL {
  DWORD dwSize;
  DWORD dwError;
  CHAR szIpAddress[16];
  CHAR szServerIpAddress[16];
} RASPPPIPA_LOCAL;

typedef struct RASPPPIPV6_LOCAL {
  DWORD dwSize;
  DWORD dwError;
  BYTE bLocalInterfaceIdentifier[8];
  BYTE bPeerInterfaceIdentifier[8];
  BYTE bLocalCompressionProtocol[2];
  BYTE bPeerCompressionProtocol[2];
} RASPPPIPV6_LOCAL;

typedef struct RASNAPSTATE_LOCAL {
  DWORD dwSize;
  DWORD dwFlags;
  DWORD isolationState;
  FILETIME probationTime;
} RASNAPSTATE_LOCAL;

typedef struct RASCTRYINFO_LOCAL {
  DWORD dwSize;
  DWORD dwCountryID;
  DWORD dwNextCountryID;
  DWORD dwCountryCode;
  DWORD dwCountryNameOffset;
} RASCTRYINFO_LOCAL;

typedef struct RASAUTODIALENTRYW_LOCAL {
  DWORD dwSize;
  DWORD dwFlags;
  DWORD dwDialingLocation;
  WCHAR szEntry[257];
} RASAUTODIALENTRYW_LOCAL;

typedef struct RASAUTODIALENTRYA_LOCAL {
  DWORD dwSize;
  DWORD dwFlags;
  DWORD dwDialingLocation;
  CHAR szEntry[257];
} RASAUTODIALENTRYA_LOCAL;

typedef struct RASSUBENTRYW_LOCAL {
  DWORD dwSize;
  DWORD dwfFlags;
  WCHAR szDeviceType[17];
  WCHAR szDeviceName[129];
  WCHAR szLocalPhoneNumber[129];
  DWORD dwAlternateOffset;
} RASSUBENTRYW_LOCAL;

typedef struct RASSUBENTRYA_LOCAL {
  DWORD dwSize;
  DWORD dwfFlags;
  CHAR szDeviceType[17];
  CHAR szDeviceName[129];
  CHAR szLocalPhoneNumber[129];
  DWORD dwAlternateOffset;
} RASSUBENTRYA_LOCAL;

typedef struct RASEAPUSERIDENTITYW_LOCAL {
  WCHAR szUserName[257];
  DWORD dwSizeofEapInfo;
  BYTE pbEapInfo[1];
} RASEAPUSERIDENTITYW_LOCAL;

typedef struct RASEAPUSERIDENTITYA_LOCAL {
  CHAR szUserName[257];
  DWORD dwSizeofEapInfo;
  BYTE pbEapInfo[1];
} RASEAPUSERIDENTITYA_LOCAL;

typedef struct RASENTRYW_LOCAL {
  DWORD dwSize;
  DWORD dwfOptions;
  DWORD dwCountryID;
  DWORD dwCountryCode;
  WCHAR szAreaCode[11];
  WCHAR szLocalPhoneNumber[129];
  DWORD dwAlternateOffset;
  BYTE ipaddr[4];
  BYTE ipaddrDns[4];
  BYTE ipaddrDnsAlt[4];
  BYTE ipaddrWins[4];
  BYTE ipaddrWinsAlt[4];
  DWORD dwFrameSize;
  DWORD dwfNetProtocols;
  DWORD dwFramingProtocol;
  WCHAR szScript[MAX_PATH];
  WCHAR szAutodialDll[MAX_PATH];
  WCHAR szAutodialFunc[MAX_PATH];
  WCHAR szDeviceType[17];
  WCHAR szDeviceName[129];
  WCHAR szX25PadType[33];
  WCHAR szX25Address[201];
  WCHAR szX25Facilities[201];
  WCHAR szX25UserData[201];
  DWORD dwChannels;
  DWORD dwReserved1;
  DWORD dwReserved2;
  DWORD dwSubEntries;
  DWORD dwDialMode;
  DWORD dwDialExtraPercent;
  DWORD dwDialExtraSampleSeconds;
  DWORD dwHangUpExtraPercent;
  DWORD dwHangUpExtraSampleSeconds;
  DWORD dwIdleDisconnectSeconds;
  DWORD dwType;
  DWORD dwEncryptionType;
  DWORD dwCustomAuthKey;
  GUID guidId;
  WCHAR szCustomDialDll[MAX_PATH];
  DWORD dwVpnStrategy;
  DWORD dwfOptions2;
  DWORD dwfOptions3;
  WCHAR szDnsSuffix[256];
  DWORD dwTcpWindowSize;
  WCHAR szPrerequisitePbk[MAX_PATH];
  WCHAR szPrerequisiteEntry[257];
  DWORD dwRedialCount;
  DWORD dwRedialPause;
} RASENTRYW_LOCAL;

typedef struct RASENTRYA_LOCAL {
  DWORD dwSize;
  DWORD dwfOptions;
  DWORD dwCountryID;
  DWORD dwCountryCode;
  CHAR szAreaCode[11];
  CHAR szLocalPhoneNumber[129];
  DWORD dwAlternateOffset;
  BYTE ipaddr[4];
  BYTE ipaddrDns[4];
  BYTE ipaddrDnsAlt[4];
  BYTE ipaddrWins[4];
  BYTE ipaddrWinsAlt[4];
  DWORD dwFrameSize;
  DWORD dwfNetProtocols;
  DWORD dwFramingProtocol;
  CHAR szScript[MAX_PATH];
  CHAR szAutodialDll[MAX_PATH];
  CHAR szAutodialFunc[MAX_PATH];
  CHAR szDeviceType[17];
  CHAR szDeviceName[129];
  CHAR szX25PadType[33];
  CHAR szX25Address[201];
  CHAR szX25Facilities[201];
  CHAR szX25UserData[201];
  DWORD dwChannels;
  DWORD dwReserved1;
  DWORD dwReserved2;
  DWORD dwSubEntries;
  DWORD dwDialMode;
  DWORD dwDialExtraPercent;
  DWORD dwDialExtraSampleSeconds;
  DWORD dwHangUpExtraPercent;
  DWORD dwHangUpExtraSampleSeconds;
  DWORD dwIdleDisconnectSeconds;
  DWORD dwType;
  DWORD dwEncryptionType;
  DWORD dwCustomAuthKey;
  GUID guidId;
  CHAR szCustomDialDll[MAX_PATH];
  DWORD dwVpnStrategy;
  DWORD dwfOptions2;
  DWORD dwfOptions3;
  CHAR szDnsSuffix[256];
  DWORD dwTcpWindowSize;
  CHAR szPrerequisitePbk[MAX_PATH];
  CHAR szPrerequisiteEntry[257];
  DWORD dwRedialCount;
  DWORD dwRedialPause;
} RASENTRYA_LOCAL;

typedef struct RAS_SUBENTRY_SLOT {
  BOOL InUse;
  DWORD Flags;
  WCHAR DeviceType[17];
  WCHAR DeviceName[129];
  WCHAR PhoneNumber[129];
  BYTE *DeviceConfig;
  DWORD DeviceConfigSize;
} RAS_SUBENTRY_SLOT;

typedef struct RAS_PBK_ENTRY {
  BOOL InUse;
  DWORD NameHash;
  WCHAR Phonebook[MAX_PATH];
  WCHAR EntryName[257];
  WCHAR PhoneNumber[129];
  WCHAR AreaCode[11];
  WCHAR DeviceType[17];
  WCHAR DeviceName[129];
  WCHAR Script[MAX_PATH];
  WCHAR AutodialDll[MAX_PATH];
  WCHAR AutodialFunc[MAX_PATH];
  WCHAR CustomDialDll[MAX_PATH];
  WCHAR DnsSuffix[256];
  WCHAR PreferredDest[257];
  WCHAR UserName[257];
  WCHAR Password[257];
  WCHAR Domain[16];
  WCHAR CallbackNumber[129];
  BOOL HasPassword;
  DWORD Options;
  DWORD Options2;
  DWORD Options3;
  DWORD CountryId;
  DWORD CountryCode;
  DWORD NetProtocols;
  DWORD FramingProtocol;
  DWORD FrameSize;
  DWORD Type;
  DWORD EncryptionType;
  DWORD VpnStrategy;
  DWORD IdleDisconnectSeconds;
  DWORD RedialCount;
  DWORD RedialPause;
  DWORD EntryMode;
  DWORD NetComponentMask;
  BOOL AutoTriggerEnabled;
  GUID Guid;
  BYTE IpAddr[4];
  BYTE IpAddrDns[4];
  BYTE IpAddrDnsAlt[4];
  BYTE *DeviceConfig;
  DWORD DeviceConfigSize;
  BYTE *CustomAuthData;
  DWORD CustomAuthSize;
  BYTE *EapUserData;
  DWORD EapUserDataSize;
  BYTE *AdvancedProps;
  DWORD AdvancedPropsSize;
  RAS_SUBENTRY_SLOT SubEntries[RAS_MAX_SUBENTRIES];
} RAS_PBK_ENTRY;

typedef struct RAS_CONN_SLOT {
  BOOL InUse;
  HANDLE Handle;
  HANDLE PortHandle;
  DWORD Generation;
  WCHAR EntryName[257];
  WCHAR Phonebook[MAX_PATH];
  WCHAR DeviceType[17];
  WCHAR DeviceName[129];
  WCHAR PhoneNumber[129];
  WCHAR IpAddress[16];
  WCHAR ServerIpAddress[16];
  WCHAR OldPassword[257];
  DWORD State;
  DWORD Error;
  DWORD SubEntry;
  ULONGLONG ConnectTick;
  ULONGLONG Luid;
  GUID EntryGuid;
  BOOL IsAutoTrigger;
  BOOL IsShared;
  RAS_STATS_LOCAL Stats;
  RASNAPSTATE_LOCAL NapState;
} RAS_CONN_SLOT;

typedef struct RAS_NOTIFY_SLOT {
  BOOL InUse;
  HANDLE Connection;
  HANDLE Event;
  DWORD Flags;
} RAS_NOTIFY_SLOT;

typedef struct RAS_ENTRY_NOTIFY_SLOT {
  BOOL InUse;
  HANDLE Handle;
  WCHAR Phonebook[MAX_PATH];
  WCHAR EntryName[257];
  HANDLE Event;
  DWORD Flags;
} RAS_ENTRY_NOTIFY_SLOT;

typedef struct RAS_AUTODIAL_SLOT {
  BOOL InUse;
  WCHAR Address[257];
  DWORD EntryCount;
  struct {
    DWORD Flags;
    DWORD DialingLocation;
    WCHAR Entry[257];
  } Entries[RAS_MAX_AUTODIAL_ENTRIES];
} RAS_AUTODIAL_SLOT;

typedef struct RAS_SCRIPT_SLOT {
  BOOL InUse;
  HANDLE Handle;
  HANDLE Port;
  HANDLE Event;
  WCHAR ScriptPath[MAX_PATH];
  CHAR IpAddress[16];
  BYTE RecvBuf[512];
  DWORD RecvLen;
  DWORD Flags;
} RAS_SCRIPT_SLOT;

typedef struct RAS_TOAST_SLOT {
  BOOL InUse;
  WCHAR EntryName[257];
  WCHAR Message[257];
  DWORD Type;
} RAS_TOAST_SLOT;

typedef struct RAS_PROXY_SLOT {
  BOOL InUse;
  WCHAR EntryName[257];
  WCHAR ProxyServer[260];
  WCHAR ProxyBypass[260];
  DWORD Flags;
} RAS_PROXY_SLOT;

typedef struct PBK_PHONE_NODE {
  DWORD Magic;
  struct PBK_PHONE_NODE *Next;
  WCHAR PhoneNumber[129];
  WCHAR AreaCode[11];
  DWORD CountryId;
  DWORD CountryCode;
  BOOL UseDialingRules;
} PBK_PHONE_NODE;

typedef struct PBK_PORT_NODE {
  DWORD Magic;
  struct PBK_PORT_NODE *Next;
  WCHAR PortName[17];
  WCHAR DeviceName[129];
  WCHAR DeviceType[17];
  DWORD Pbdt;
  DWORD Flags;
} PBK_PORT_NODE;

typedef struct PBK_LINK_NODE {
  DWORD Magic;
  struct PBK_LINK_NODE *Next;
  PBK_PORT_NODE Port;
  PBK_PHONE_NODE *Phones;
  DWORD Bps;
  BOOL Enabled;
  BOOL OverridePref;
} PBK_LINK_NODE;

typedef struct PBK_ENTRY_NODE {
  DWORD Magic;
  struct PBK_ENTRY_NODE *Next;
  WCHAR EntryName[257];
  DWORD EntryType;
  DWORD VpnStrategy;
  DWORD NetProtocols;
  DWORD FramingProtocol;
  DWORD Options;
  PBK_LINK_NODE *Links;
  GUID Guid;
} PBK_ENTRY_NODE;

typedef struct PBK_FILE {
  DWORD Magic;
  WCHAR Path[MAX_PATH];
  DWORD Flags;
  PBK_ENTRY_NODE *Entries;
  DWORD EntryCount;
} PBK_FILE;

typedef struct DDM_PBK_CTX {
  DWORD Magic;
  WCHAR Phonebook[MAX_PATH];
  WCHAR EntryName[257];
  ULONGLONG Luid;
  DWORD VpnStrategy;
  DWORD Type;
  WCHAR Destination[257];
} DDM_PBK_CTX;

typedef struct RAS_DEVICE_DESC {
  LPCWSTR Type;
  LPCWSTR Name;
  DWORD Pbdt;
} RAS_DEVICE_DESC;

typedef struct RAS_COUNTRY_DESC {
  DWORD Id;
  DWORD Code;
  LPCWSTR Name;
} RAS_COUNTRY_DESC;

typedef struct RAS_ERR_TEXT {
  DWORD Code;
  LPCWSTR Text;
} RAS_ERR_TEXT;

static const RAS_DEVICE_DESC g_ras_devices[] = {
  {L"vpn", L"WAN Miniport (IKEv2)", PBDT_Ikev2},
  {L"vpn", L"WAN Miniport (L2TP)", PBDT_L2tp},
  {L"vpn", L"WAN Miniport (PPTP)", PBDT_Pptp},
  {L"vpn", L"WAN Miniport (SSTP)", PBDT_Sstp},
  {L"pppoe", L"WAN Miniport (PPPOE)", PBDT_Pppoe},
};

static const RAS_COUNTRY_DESC g_ras_countries[] = {
  {1u, 1u, L"United States of America"},
  {33u, 33u, L"France"},
  {44u, 44u, L"United Kingdom"},
  {49u, 49u, L"Germany"},
  {81u, 81u, L"Japan"},
  {107u, 1u, L"Canada"},
};

static const RAS_ERR_TEXT g_ras_errors[] = {
  {0u, L"The operation completed successfully."},
  {5u, L"Access is denied."},
  {6u, L"The handle is invalid."},
  {8u, L"Not enough memory resources are available."},
  {87u, L"The parameter is incorrect."},
  {122u, L"The data area passed to a system call is too small."},
  {123u, L"The phonebook entry name is not valid."},
  {183u, L"The phonebook entry already exists."},
  {232u, L"No data is available."},
  {259u, L"No more data is available."},
  {603u, L"The caller's buffer is too small."},
  {604u, L"Wrong information was specified."},
  {606u, L"The port is not connected."},
  {608u, L"A device was specified that does not exist."},
  {609u, L"A device type was specified that does not exist."},
  {610u, L"The buffer is invalid."},
  {621u, L"The system could not open the phonebook file."},
  {622u, L"The system could not load the phonebook file."},
  {623u, L"The system could not find the phonebook entry for this connection."},
  {624u, L"The system could not update the phonebook file."},
  {625u, L"The system found invalid information in the phonebook."},
  {631u, L"The connection was disconnected by the user."},
  {632u, L"An incorrect structure size was detected."},
  {635u, L"Unknown error."},
  {660u, L"No response from the remote server."},
  {668u, L"The connection was terminated."},
  {679u, L"The system could not detect carrier."},
  {680u, L"There was no dial tone."},
  {691u, L"The remote connection was denied because authentication failed."},
  {710u, L"Serial overrun errors were detected while communicating."},
  {720u, L"A connection to the remote computer could not be established."},
  {731u, L"The protocol is not configured."},
  {734u, L"The PPP link control protocol was terminated."},
  {798u, L"A certificate could not be found for EAP."},
  {1004u, L"Invalid flags."},
  {1168u, L"Element not found."},
  {1223u, L"The operation was canceled by the user."},
};

static RTL_SRWLOCK g_ras_lock = SRWLOCK_INIT;
static RAS_CONN_SLOT g_ras_conns[RAS_MAX_CONNS];
static RAS_PBK_ENTRY g_ras_entries[RAS_MAX_ENTRIES];
static RAS_NOTIFY_SLOT g_ras_notifies[RAS_MAX_NOTIFIES];
static RAS_ENTRY_NOTIFY_SLOT g_ras_entry_notifies[RAS_MAX_ENTRY_NOTIFIES];
static RAS_AUTODIAL_SLOT g_ras_autodial[RAS_MAX_AUTODIAL];
static RAS_SCRIPT_SLOT g_ras_scripts[RAS_MAX_SCRIPTS];
static RAS_TOAST_SLOT g_ras_toasts[RAS_MAX_TOASTS];
static RAS_PROXY_SLOT g_ras_proxies[RAS_MAX_PROXIES];
static BOOL g_autodial_enabled[RAS_MAX_AUTODIAL_LOCS];
static DWORD g_autodial_params[RAS_MAX_AUTODIAL_PARAMS] = {
  0u, 0u, 100u, 3u, 5u, 0u, 0u, 0u
};
static BOOL g_shared_autodial;
static WCHAR g_shared_conn_pbk[MAX_PATH];
static WCHAR g_shared_conn_entry[257];
static BOOL g_has_shared_conn;
static DWORD g_next_gen = 1u;
static DWORD g_parser_tls = TLS_OUT_OF_INDEXES;

static DWORD hash_wstr_ci(LPCWSTR s)
{
  DWORD h = 2166136261u;
  if (!s) {
    return 0u;
  }

  while (*s) {
    WCHAR c = towlower(*s++);
    h ^= (DWORD)c;
    h *= 16777619u;
  }

  return h;
}

static LPCWSTR ansi_to_wide_buf(LPCSTR src, WCHAR *buf, int cap)
{
  if (!src) {
    return nullptr;
  }

  if (!*src) {
    buf[0] = 0;
    return buf;
  }

  int n = MultiByteToWideChar(CP_ACP, 0, src, -1, buf, cap);
  if (n <= 0) {
    buf[0] = 0;
  }

  return buf;
}

static void wide_to_ansi_buf(LPCWSTR src, CHAR *dst, int cap)
{
  if (!dst || cap <= 0) {
    return;
  }

  if (!src || !*src) {
    dst[0] = 0;
    return;
  }

  int n = WideCharToMultiByte(
    CP_ACP, 0, src, -1, dst, cap, nullptr, nullptr
  );
  if (n <= 0) {
    dst[0] = 0;
  }
}

static BOOL get_pbk_dir_impl(DWORD mode, LPWSTR out, DWORD cch)
{
  if (!out || cch == 0) {
    return FALSE;
  }

  LPCWSTR tmpl = L"%ProgramData%\\Microsoft\\Network\\Connections\\Pbk\\";
  if (mode == 1u) {
    tmpl = L"%AppData%\\Microsoft\\Network\\Connections\\Pbk\\";
  }
  else if (mode == 2u) {
    tmpl = L"%SystemRoot%\\System32\\ras\\";
  }

  WCHAR expanded[MAX_PATH];
  DWORD n = ExpandEnvironmentStringsW(tmpl, expanded, MAX_PATH);
  if (!n || n >= MAX_PATH) {
    return FALSE;
  }

  if (n > cch) {
    return FALSE;
  }

  lstrcpynW(out, expanded, (int)cch);
  return TRUE;
}

static BOOL get_default_pbk_path(LPWSTR out, DWORD cch)
{
  WCHAR dir[MAX_PATH];
  if (!get_pbk_dir_impl(0u, dir, MAX_PATH)) {
    return FALSE;
  }

  static const WCHAR suffix[] = L"rasphone.pbk";
  SIZE_T dlen = wcslen(dir);
  SIZE_T slen = wcslen(suffix);
  if (dlen + slen + 1u > cch) {
    return FALSE;
  }

  memcpy(out, dir, dlen * sizeof(WCHAR));
  memcpy(out + dlen, suffix, (slen + 1u) * sizeof(WCHAR));
  return TRUE;
}

static void resolve_pbk_path(LPCWSTR phonebook, WCHAR out[MAX_PATH])
{
  if (phonebook && *phonebook) {
    lstrcpynW(out, phonebook, MAX_PATH);
    return;
  }

  if (!get_default_pbk_path(out, MAX_PATH)) {
    out[0] = 0;
  }
}

static BOOL is_valid_entry_name_w(LPCWSTR name)
{
  if (!name || !*name) {
    return FALSE;
  }

  SIZE_T len = wcslen(name);
  if (len == 0u || len > 256u) {
    return FALSE;
  }

  if (name[0] == L' ' || name[0] == L'.') {
    return FALSE;
  }

  for (SIZE_T i = 0; i < len; i++) {
    WCHAR c = name[i];
    if (c < 0x20u || c == L'?' || c == L'\\' || c == L'/' ||
        c == L':' || c == L'*' || c == L'<' || c == L'>' ||
        c == L'|' || c == L'"') {
      return FALSE;
    }
  }

  return TRUE;
}

static void free_entry_slot_allocs(RAS_PBK_ENTRY *e)
{
  HANDLE heap = GetProcessHeap();
  if (e->DeviceConfig) {
    HeapFree(heap, 0, e->DeviceConfig);
    e->DeviceConfig = nullptr;
    e->DeviceConfigSize = 0u;
  }

  if (e->CustomAuthData) {
    HeapFree(heap, 0, e->CustomAuthData);
    e->CustomAuthData = nullptr;
    e->CustomAuthSize = 0u;
  }

  if (e->EapUserData) {
    HeapFree(heap, 0, e->EapUserData);
    e->EapUserData = nullptr;
    e->EapUserDataSize = 0u;
  }

  if (e->AdvancedProps) {
    HeapFree(heap, 0, e->AdvancedProps);
    e->AdvancedProps = nullptr;
    e->AdvancedPropsSize = 0u;
  }

  for (DWORD i = 0; i < RAS_MAX_SUBENTRIES; i++) {
    if (e->SubEntries[i].DeviceConfig) {
      HeapFree(heap, 0, e->SubEntries[i].DeviceConfig);
      e->SubEntries[i].DeviceConfig = nullptr;
      e->SubEntries[i].DeviceConfigSize = 0u;
    }
  }
}

static void signal_conn_notify_locked(HANDLE conn, DWORD flag)
{
  for (DWORD i = 0; i < RAS_MAX_NOTIFIES; i++) {
    RAS_NOTIFY_SLOT *n = &g_ras_notifies[i];
    if (!n->InUse || !n->Event) {
      continue;
    }

    if ((n->Flags & flag) &&
        (n->Connection == INVALID_HANDLE_VALUE ||
         n->Connection == nullptr ||
         n->Connection == conn)) {
      SetEvent(n->Event);
    }
  }
}

static void signal_entry_notify_locked(LPCWSTR pbk, LPCWSTR entry)
{
  for (DWORD i = 0; i < RAS_MAX_ENTRY_NOTIFIES; i++) {
    RAS_ENTRY_NOTIFY_SLOT *n = &g_ras_entry_notifies[i];
    if (!n->InUse || !n->Event) {
      continue;
    }

    if (n->EntryName[0] && entry && _wcsicmp(n->EntryName, entry) != 0) {
      continue;
    }

    if (n->Phonebook[0] && pbk && _wcsicmp(n->Phonebook, pbk) != 0) {
      continue;
    }

    SetEvent(n->Event);
  }
}

static RAS_CONN_SLOT *find_conn_locked(HANDLE connection)
{
  ULONG_PTR raw = (ULONG_PTR)connection;
  if (!connection || (raw & 0xFFFF0000u) != RAS_HANDLE_TAG) {
    return nullptr;
  }

  DWORD idx = (DWORD)(raw & RAS_HANDLE_SLOT_MASK);
  RAS_CONN_SLOT *slot = &g_ras_conns[idx];
  if (!slot->InUse || slot->Handle != connection) {
    return nullptr;
  }

  return slot;
}

static RAS_PBK_ENTRY *find_entry_locked(LPCWSTR phonebook, LPCWSTR name)
{
  if (!name || !*name) {
    return nullptr;
  }

  WCHAR pbk[MAX_PATH];
  resolve_pbk_path(phonebook, pbk);
  DWORD h = hash_wstr_ci(name);

  for (DWORD i = 0; i < RAS_MAX_ENTRIES; i++) {
    RAS_PBK_ENTRY *e = &g_ras_entries[i];
    if (!e->InUse || e->NameHash != h) {
      continue;
    }

    if (_wcsicmp(e->EntryName, name) != 0) {
      continue;
    }

    if (phonebook && *phonebook && e->Phonebook[0] &&
        _wcsicmp(e->Phonebook, pbk) != 0) {
      continue;
    }

    return e;
  }

  return nullptr;
}

static RAS_PBK_ENTRY *alloc_entry_locked(LPCWSTR phonebook, LPCWSTR name)
{
  RAS_PBK_ENTRY *existing = find_entry_locked(phonebook, name);
  if (existing) {
    return existing;
  }

  for (DWORD i = 0; i < RAS_MAX_ENTRIES; i++) {
    RAS_PBK_ENTRY *e = &g_ras_entries[i];
    if (!e->InUse) {
      memset(e, 0, sizeof(*e));
      e->InUse = TRUE;
      e->NameHash = hash_wstr_ci(name);
      resolve_pbk_path(phonebook, e->Phonebook);
      lstrcpynW(e->EntryName, name, 257);
      lstrcpynW(e->DeviceType, L"vpn", 17);
      lstrcpynW(e->DeviceName, L"WAN Miniport (IKEv2)", 129);
      e->CountryId = 1u;
      e->CountryCode = 1u;
      e->FramingProtocol = 1u;
      e->NetProtocols = 4u;
      e->Type = 2u;
      e->RedialCount = 3u;
      e->RedialPause = 60u;
      e->Guid.Data1 = e->NameHash;
      e->Guid.Data2 = (WORD)(i + 1u);
      e->Guid.Data3 = 0x4200u;
      return e;
    }
  }

  return nullptr;
}

static void cleanup_all_state(void)
{
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  for (DWORD i = 0; i < RAS_MAX_ENTRIES; i++) {
    if (g_ras_entries[i].InUse) {
      free_entry_slot_allocs(&g_ras_entries[i]);
      g_ras_entries[i].InUse = FALSE;
    }
  }

  memset(g_ras_conns, 0, sizeof(g_ras_conns));
  memset(g_ras_notifies, 0, sizeof(g_ras_notifies));
  memset(g_ras_entry_notifies, 0, sizeof(g_ras_entry_notifies));
  memset(g_ras_autodial, 0, sizeof(g_ras_autodial));
  memset(g_ras_scripts, 0, sizeof(g_ras_scripts));
  memset(g_ras_toasts, 0, sizeof(g_ras_toasts));
  memset(g_ras_proxies, 0, sizeof(g_ras_proxies));
  g_has_shared_conn = FALSE;
  RtlReleaseSRWLockExclusive(&g_ras_lock);
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
  (void)instance;
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    g_parser_tls = TlsAlloc();
  }
  else if (reason == DLL_PROCESS_DETACH) {
    cleanup_all_state();
    if (g_parser_tls != TLS_OUT_OF_INDEXES) {
      TlsFree(g_parser_tls);
      g_parser_tls = TLS_OUT_OF_INDEXES;
    }
  }

  return TRUE;
}

static DWORD parse_pbk_entries(
  LPCWSTR phonebook,
  WCHAR names[][257],
  DWORD cap
)
{
  WCHAR path[MAX_PATH];
  resolve_pbk_path(phonebook, path);
  if (!path[0]) {
    return 0u;
  }

  HANDLE f = CreateFileW(
    path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL, nullptr
  );
  if (f == INVALID_HANDLE_VALUE) {
    return 0u;
  }

  LARGE_INTEGER sz = {0};
  if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 65536) {
    CloseHandle(f);
    return 0u;
  }

  char *buf = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)sz.LowPart + 1u);
  if (!buf) {
    CloseHandle(f);
    return 0u;
  }

  DWORD got = 0u;
  BOOL ok = ReadFile(f, buf, sz.LowPart, &got, nullptr);
  CloseHandle(f);
  if (!ok) {
    HeapFree(GetProcessHeap(), 0, buf);
    return 0u;
  }

  buf[got] = 0;
  DWORD count = 0u;
  const char *p = buf;
  while (*p && count < cap) {
    while (*p == '\r' || *p == '\n' || *p == ' ' || *p == '\t') {
      p++;
    }

    if (*p == '[') {
      p++;
      const char *start = p;
      while (*p && *p != ']' && *p != '\r' && *p != '\n') {
        p++;
      }

      if (*p == ']' && p > start) {
        int len = (int)(p - start);
        if (len > 256) {
          len = 256;
        }

        int wlen = MultiByteToWideChar(
          CP_ACP, 0, start, len, names[count], 256
        );
        if (wlen > 0) {
          names[count][wlen] = 0;
          count++;
        }
      }
    }

    while (*p && *p != '\n') {
      p++;
    }
  }

  HeapFree(GetProcessHeap(), 0, buf);
  return count;
}

static DWORD collect_all_entry_names(
  LPCWSTR phonebook,
  WCHAR names[][257],
  DWORD cap
)
{
  DWORD total = parse_pbk_entries(phonebook, names, cap);
  WCHAR pbk[MAX_PATH];
  resolve_pbk_path(phonebook, pbk);

  RtlAcquireSRWLockShared(&g_ras_lock);
  for (DWORD i = 0; i < RAS_MAX_ENTRIES && total < cap; i++) {
    RAS_PBK_ENTRY *e = &g_ras_entries[i];
    if (!e->InUse) {
      continue;
    }

    if (phonebook && *phonebook && e->Phonebook[0] &&
        _wcsicmp(e->Phonebook, pbk) != 0) {
      continue;
    }

    BOOL dup = FALSE;
    for (DWORD j = 0; j < total; j++) {
      if (_wcsicmp(names[j], e->EntryName) == 0) {
        dup = TRUE;
        break;
      }
    }

    if (!dup) {
      lstrcpynW(names[total], e->EntryName, 257);
      total++;
    }
  }
  RtlReleaseSRWLockShared(&g_ras_lock);
  return total;
}

static LPCWSTR lookup_error_text(DWORD err)
{
  SIZE_T n = sizeof(g_ras_errors) / sizeof(g_ras_errors[0]);
  for (SIZE_T i = 0; i < n; i++) {
    if (g_ras_errors[i].Code == err) {
      return g_ras_errors[i].Text;
    }
  }

  return nullptr;
}

DWORD WINAPI RasGetErrorStringW(
  UINT error_val,
  LPWSTR error_str,
  DWORD buf_size
)
{
  if (!error_str || buf_size == 0u) {
    return ERROR_INVALID_PARAMETER;
  }

  LPCWSTR msg = lookup_error_text(error_val);
  WCHAR fallback[64];
  if (!msg) {
    _snwprintf(fallback, 64, L"RAS error %u.", error_val);
    msg = fallback;
  }

  DWORD need = (DWORD)wcslen(msg) + 1u;
  if (buf_size < need) {
    return ERROR_INSUFFICIENT_BUFFER;
  }

  memcpy(error_str, msg, need * sizeof(WCHAR));
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetErrorStringA(
  UINT error_val,
  LPSTR error_str,
  DWORD buf_size
)
{
  if (!error_str || buf_size == 0u) {
    return ERROR_INVALID_PARAMETER;
  }

  WCHAR wmsg[256];
  DWORD rc = RasGetErrorStringW(error_val, wmsg, 256u);
  if (rc != ERROR_SUCCESS) {
    return rc;
  }

  int need = WideCharToMultiByte(
    CP_ACP, 0, wmsg, -1, nullptr, 0, nullptr, nullptr
  );
  if (need <= 0 || (DWORD)need > buf_size) {
    return ERROR_INSUFFICIENT_BUFFER;
  }

  WideCharToMultiByte(
    CP_ACP, 0, wmsg, -1, error_str, (int)buf_size, nullptr, nullptr
  );
  return ERROR_SUCCESS;
}

DWORD WINAPIV RasGetErrorStringEx(
  UINT error_val,
  LPWSTR error_str,
  DWORD buf_size,
  ...
)
{
  if (!error_str || buf_size == 0u) {
    return ERROR_INVALID_PARAMETER;
  }

  va_list ap;
  va_start(ap, buf_size);
  va_end(ap);
  return RasGetErrorStringW(error_val, error_str, buf_size);
}

DWORD WINAPI RasGetConnectionErrorStringW(
  HANDLE connection,
  LPWSTR *out_str
)
{
  if (!out_str) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_str = nullptr;
  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(connection);
  if (!c) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  DWORD err = c->Error;
  RtlReleaseSRWLockShared(&g_ras_lock);

  WCHAR buf[256];
  DWORD rc = RasGetErrorStringW(err, buf, 256u);
  if (rc != ERROR_SUCCESS) {
    return rc;
  }

  SIZE_T bytes = (wcslen(buf) + 1u) * sizeof(WCHAR);
  LPWSTR copy = HeapAlloc(GetProcessHeap(), 0, bytes);
  if (!copy) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  memcpy(copy, buf, bytes);
  *out_str = copy;
  return ERROR_SUCCESS;
}

static DWORD enum_connections_impl(
  PVOID connections,
  LPDWORD bytes,
  LPDWORD count,
  BOOL wide
)
{
  if (!bytes || !count) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD elem_size = 0u;
  if (connections) {
    if (*bytes < sizeof(DWORD)) {
      return RAS_ERR_INVALID_SIZE;
    }

    elem_size = *(const DWORD *)connections;
    if (elem_size < sizeof(DWORD)) {
      return RAS_ERR_INVALID_SIZE;
    }
  }
  else {
    elem_size = wide ? 820u : 412u;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  DWORD total = 0u;
  for (DWORD i = 0; i < RAS_MAX_CONNS; i++) {
    if (g_ras_conns[i].InUse) {
      total++;
    }
  }

  DWORD needed = total * elem_size;
  if (total > 0u && (!connections || *bytes < needed)) {
    *bytes = needed;
    *count = total;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  BYTE *dst = connections;
  DWORD idx = 0u;
  for (DWORD i = 0; i < RAS_MAX_CONNS && dst; i++) {
    RAS_CONN_SLOT *c = &g_ras_conns[i];
    if (!c->InUse) {
      continue;
    }

    BYTE *slot = dst + (SIZE_T)idx * elem_size;
    memset(slot, 0, elem_size);
    *(DWORD *)slot = elem_size;
    SIZE_T off = sizeof(DWORD);
    if (elem_size >= off + sizeof(HANDLE)) {
      memcpy(slot + off, &c->Handle, sizeof(HANDLE));
    }

    off += sizeof(HANDLE);
    if (wide) {
      if (elem_size >= off + 257u * sizeof(WCHAR)) {
        lstrcpynW((LPWSTR)(slot + off), c->EntryName, 257);
      }
      off += 257u * sizeof(WCHAR);
      if (elem_size >= off + 17u * sizeof(WCHAR)) {
        lstrcpynW((LPWSTR)(slot + off), c->DeviceType, 17);
      }
      off += 17u * sizeof(WCHAR);
      if (elem_size >= off + 129u * sizeof(WCHAR)) {
        lstrcpynW((LPWSTR)(slot + off), c->DeviceName, 129);
      }
    }
    else {
      if (elem_size >= off + 257u) {
        wide_to_ansi_buf(c->EntryName, (LPSTR)(slot + off), 257);
      }
      off += 257u;
      if (elem_size >= off + 17u) {
        wide_to_ansi_buf(c->DeviceType, (LPSTR)(slot + off), 17);
      }
      off += 17u;
      if (elem_size >= off + 129u) {
        wide_to_ansi_buf(c->DeviceName, (LPSTR)(slot + off), 129);
      }
    }

    idx++;
  }

  *bytes = needed;
  *count = total;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasEnumConnectionsW(
  PVOID connections,
  LPDWORD bytes,
  LPDWORD count
)
{
  return enum_connections_impl(connections, bytes, count, TRUE);
}

DWORD WINAPI RasEnumConnectionsA(
  PVOID connections,
  LPDWORD bytes,
  LPDWORD count
)
{
  return enum_connections_impl(connections, bytes, count, FALSE);
}

DWORD WINAPI RasEnumEntriesW(
  LPCWSTR reserved,
  LPCWSTR phonebook,
  PVOID entries,
  LPDWORD bytes,
  LPDWORD count
)
{
  if (reserved) {
    return ERROR_NOT_SUPPORTED;
  }

  if (!bytes || !count) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD elem_size = sizeof(RASENTRYNAMEW_LOCAL);
  if (entries) {
    if (*bytes < sizeof(DWORD)) {
      return RAS_ERR_INVALID_SIZE;
    }

    elem_size = *(const DWORD *)entries;
    if (elem_size < sizeof(RASENTRYNAMEW_LOCAL)) {
      return RAS_ERR_INVALID_SIZE;
    }
  }

  WCHAR found[64][257];
  DWORD total = collect_all_entry_names(phonebook, found, 64u);
  DWORD needed = total * elem_size;
  if (total > 0u && (!entries || *bytes < needed)) {
    *bytes = needed;
    *count = total;
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  BYTE *dst = entries;
  for (DWORD i = 0; i < total && dst; i++) {
    BYTE *slot = dst + (SIZE_T)i * elem_size;
    memset(slot, 0, elem_size);
    RASENTRYNAMEW_LOCAL *e = (RASENTRYNAMEW_LOCAL *)slot;
    e->dwSize = elem_size;
    lstrcpynW(e->szEntryName, found[i], 257);
  }

  *bytes = needed;
  *count = total;
  return ERROR_SUCCESS;
}

DWORD WINAPI RasEnumEntriesA(
  LPCSTR reserved,
  LPCSTR phonebook,
  PVOID entries,
  LPDWORD bytes,
  LPDWORD count
)
{
  if (reserved) {
    return ERROR_NOT_SUPPORTED;
  }

  if (!bytes || !count) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD elem_size = sizeof(RASENTRYNAMEA_LOCAL);
  if (entries) {
    if (*bytes < sizeof(DWORD)) {
      return RAS_ERR_INVALID_SIZE;
    }

    elem_size = *(const DWORD *)entries;
    if (elem_size < sizeof(RASENTRYNAMEA_LOCAL)) {
      return RAS_ERR_INVALID_SIZE;
    }
  }

  WCHAR wpbk[MAX_PATH];
  LPCWSTR pbk = ansi_to_wide_buf(phonebook, wpbk, MAX_PATH);

  WCHAR found[64][257];
  DWORD total = collect_all_entry_names(pbk, found, 64u);
  DWORD needed = total * elem_size;
  if (total > 0u && (!entries || *bytes < needed)) {
    *bytes = needed;
    *count = total;
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  BYTE *dst = entries;
  for (DWORD i = 0; i < total && dst; i++) {
    BYTE *slot = dst + (SIZE_T)i * elem_size;
    memset(slot, 0, elem_size);
    RASENTRYNAMEA_LOCAL *e = (RASENTRYNAMEA_LOCAL *)slot;
    e->dwSize = elem_size;
    wide_to_ansi_buf(found[i], e->szEntryName, 257);
  }

  *bytes = needed;
  *count = total;
  return ERROR_SUCCESS;
}

DWORD WINAPI RasConnectionNotificationW(
  HANDLE connection,
  HANDLE event,
  DWORD flags
)
{
  if (!event) {
    return ERROR_INVALID_PARAMETER;
  }

  if (!flags || (flags & ~RASCN_VALID_MASK)) {
    return RAS_ERR_INVALID_FLAG;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  for (DWORD i = 0; i < RAS_MAX_NOTIFIES; i++) {
    RAS_NOTIFY_SLOT *n = &g_ras_notifies[i];
    if (!n->InUse) {
      n->InUse = TRUE;
      n->Connection = connection;
      n->Event = event;
      n->Flags = flags;
      RtlReleaseSRWLockExclusive(&g_ras_lock);
      return ERROR_SUCCESS;
    }
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_NOT_ENOUGH_MEMORY;
}

DWORD WINAPI RasConnectionNotificationA(
  HANDLE connection,
  HANDLE event,
  DWORD flags
)
{
  return RasConnectionNotificationW(connection, event, flags);
}

DWORD WINAPI RasGetConnectStatusW(HANDLE connection, PVOID status_ptr)
{
  RASCONNSTATUSW_LOCAL *st = status_ptr;
  if (!st || st->dwSize < sizeof(RASCONNSTATUSW_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(connection);
  if (!c) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  st->rasconnstate = c->State;
  st->dwError = c->Error;
  lstrcpynW(st->szDeviceType, c->DeviceType, 17);
  lstrcpynW(st->szDeviceName, c->DeviceName, 129);
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetConnectStatusA(HANDLE connection, PVOID status_ptr)
{
  RASCONNSTATUSA_LOCAL *st = status_ptr;
  if (!st || st->dwSize < sizeof(RASCONNSTATUSA_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(connection);
  if (!c) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  st->rasconnstate = c->State;
  st->dwError = c->Error;
  wide_to_ansi_buf(c->DeviceType, st->szDeviceType, 17);
  wide_to_ansi_buf(c->DeviceName, st->szDeviceName, 129);
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasHangUpW(HANDLE connection)
{
  if (!connection) {
    return RAS_ERR_INVALID_HANDLE;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(connection);
  if (!c) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  c->State = RASCS_Disconnected;
  c->InUse = FALSE;
  signal_conn_notify_locked(connection, RASCN_Disconnection);
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasHangUpA(HANDLE connection)
{
  return RasHangUpW(connection);
}

static DWORD create_connection_locked(
  LPCWSTR phonebook,
  LPCWSTR entry_name,
  LPCWSTR phone_num,
  BOOL auto_trigger,
  HANDLE *out_handle
)
{
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry_name);
  if (!e && (!phone_num || !*phone_num)) {
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  for (DWORD i = 0; i < RAS_MAX_CONNS; i++) {
    RAS_CONN_SLOT *c = &g_ras_conns[i];
    if (c->InUse) {
      continue;
    }

    memset(c, 0, sizeof(*c));
    c->InUse = TRUE;
    c->Generation = (g_next_gen++ & 0xFFu);
    if (c->Generation == 0u) {
      c->Generation = 1u;
    }

    c->Handle = (HANDLE)(ULONG_PTR)(
      RAS_HANDLE_TAG | (c->Generation << 8) | i
    );
    c->PortHandle = (HANDLE)(ULONG_PTR)(
      RAS_PORT_TAG | (c->Generation << 8) | i
    );
    resolve_pbk_path(phonebook, c->Phonebook);
    if (entry_name && *entry_name) {
      lstrcpynW(c->EntryName, entry_name, 257);
    }

    if (e) {
      lstrcpynW(c->DeviceType, e->DeviceType, 17);
      lstrcpynW(c->DeviceName, e->DeviceName, 129);
      lstrcpynW(
        c->PhoneNumber,
        (phone_num && *phone_num) ? phone_num : e->PhoneNumber,
        129
      );
      c->EntryGuid = e->Guid;
    }
    else {
      lstrcpynW(c->DeviceType, L"vpn", 17);
      lstrcpynW(c->DeviceName, L"WAN Miniport (IKEv2)", 129);
      lstrcpynW(c->PhoneNumber, phone_num, 129);
    }

    lstrcpynW(c->IpAddress, L"10.0.0.2", 16);
    lstrcpynW(c->ServerIpAddress, L"10.0.0.1", 16);
    c->State = RASCS_Connected;
    c->Error = ERROR_SUCCESS;
    c->SubEntry = 1u;
    c->ConnectTick = GetTickCount64();
    c->Luid = ((ULONGLONG)23u << 48) | (ULONGLONG)(i + 1u);
    c->IsAutoTrigger = auto_trigger;
    c->Stats.dwSize = sizeof(RAS_STATS_LOCAL);
    c->Stats.dwBps = 100000000u;
    c->NapState.dwSize = sizeof(RASNAPSTATE_LOCAL);
    signal_conn_notify_locked(c->Handle, RASCN_Connection);
    *out_handle = c->Handle;
    return ERROR_SUCCESS;
  }

  return ERROR_NOT_ENOUGH_MEMORY;
}

DWORD WINAPI RasDialW(
  PVOID dial_extensions,
  LPCWSTR phonebook,
  PVOID dial_params,
  DWORD notifier_type,
  PVOID notifier,
  HANDLE *out_conn
)
{
  (void)dial_extensions;
  (void)notifier_type;
  (void)notifier;
  if (!dial_params || !out_conn) {
    return ERROR_INVALID_PARAMETER;
  }

  RASDIALPARAMSW_LOCAL *dp = dial_params;
  if (dp->dwSize < sizeof(RASDIALPARAMSW_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  *out_conn = nullptr;
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  DWORD rc = create_connection_locked(
    phonebook, dp->szEntryName, dp->szPhoneNumber, FALSE, out_conn
  );
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return rc;
}

DWORD WINAPI RasDialA(
  PVOID dial_extensions,
  LPCSTR phonebook,
  PVOID dial_params,
  DWORD notifier_type,
  PVOID notifier,
  HANDLE *out_conn
)
{
  if (!dial_params || !out_conn) {
    return ERROR_INVALID_PARAMETER;
  }

  RASDIALPARAMSA_LOCAL *dpa = dial_params;
  if (dpa->dwSize < sizeof(RASDIALPARAMSA_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  WCHAR wpbk[MAX_PATH];
  LPCWSTR pbk = ansi_to_wide_buf(phonebook, wpbk, MAX_PATH);
  RASDIALPARAMSW_LOCAL dpw;
  memset(&dpw, 0, sizeof(dpw));
  dpw.dwSize = sizeof(dpw);
  ansi_to_wide_buf(dpa->szEntryName, dpw.szEntryName, 257);
  ansi_to_wide_buf(dpa->szPhoneNumber, dpw.szPhoneNumber, 129);
  ansi_to_wide_buf(dpa->szCallbackNumber, dpw.szCallbackNumber, 129);
  ansi_to_wide_buf(dpa->szUserName, dpw.szUserName, 257);
  ansi_to_wide_buf(dpa->szPassword, dpw.szPassword, 257);
  ansi_to_wide_buf(dpa->szDomain, dpw.szDomain, 16);
  return RasDialW(
    dial_extensions, pbk, &dpw, notifier_type, notifier, out_conn
  );
}

DWORD WINAPI RasGetSubEntryHandleW(
  HANDLE conn,
  DWORD sub_entry,
  HANDLE *out_handle
)
{
  if (!out_handle || sub_entry == 0u) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  if (!c) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  if (sub_entry > RAS_MAX_SUBENTRIES) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_INVALID_PARAMETER;
  }

  *out_handle = c->Handle;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetSubEntryHandleA(
  HANDLE conn,
  DWORD sub_entry,
  HANDLE *out_handle
)
{
  return RasGetSubEntryHandleW(conn, sub_entry, out_handle);
}

DWORD WINAPI RasUpdateConnection(HANDLE conn, PVOID update_info)
{
  if (!update_info) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  if (!c) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  signal_conn_notify_locked(conn, RASCN_ReConnection);
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetEntryHrasconnW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  HANDLE *out_conn
)
{
  if (!entry || !*entry || !out_conn) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_conn = nullptr;
  WCHAR pbk[MAX_PATH];
  resolve_pbk_path(phonebook, pbk);

  RtlAcquireSRWLockShared(&g_ras_lock);
  for (DWORD i = 0; i < RAS_MAX_CONNS; i++) {
    RAS_CONN_SLOT *c = &g_ras_conns[i];
    if (!c->InUse) {
      continue;
    }

    if (_wcsicmp(c->EntryName, entry) != 0) {
      continue;
    }

    if (phonebook && *phonebook && c->Phonebook[0] &&
        _wcsicmp(c->Phonebook, pbk) != 0) {
      continue;
    }

    *out_conn = c->Handle;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_SUCCESS;
  }
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

HANDLE WINAPI RasGetHport(HANDLE conn)
{
  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  HANDLE port = c ? c->PortHandle : INVALID_HANDLE_VALUE;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return port;
}

DWORD WINAPI RasGetConnectionStatistics(HANDLE conn, PVOID stats_ptr)
{
  RAS_STATS_LOCAL *st = stats_ptr;
  if (!st || st->dwSize < sizeof(RAS_STATS_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  if (!c) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  DWORD orig_size = st->dwSize;
  *st = c->Stats;
  st->dwSize = orig_size;
  ULONGLONG now = GetTickCount64();
  ULONGLONG dur = now >= c->ConnectTick ? now - c->ConnectTick : 0u;
  st->dwConnectDuration = (DWORD)dur;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasClearConnectionStatistics(HANDLE conn)
{
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  if (!c) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  DWORD bps = c->Stats.dwBps;
  memset(&c->Stats, 0, sizeof(c->Stats));
  c->Stats.dwSize = sizeof(RAS_STATS_LOCAL);
  c->Stats.dwBps = bps;
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetLinkStatistics(
  HANDLE conn,
  DWORD sub_entry,
  PVOID stats_ptr
)
{
  if (sub_entry == 0u || sub_entry > RAS_MAX_SUBENTRIES) {
    return ERROR_INVALID_PARAMETER;
  }

  return RasGetConnectionStatistics(conn, stats_ptr);
}

DWORD WINAPI RasClearLinkStatistics(HANDLE conn, DWORD sub_entry)
{
  if (sub_entry == 0u || sub_entry > RAS_MAX_SUBENTRIES) {
    return ERROR_INVALID_PARAMETER;
  }

  return RasClearConnectionStatistics(conn);
}

DWORD WINAPI RasGetProjectionInfoW(
  HANDLE conn,
  DWORD projection,
  PVOID buf,
  LPDWORD pcb
)
{
  if (!pcb) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  if (!c) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  if (projection == RASP_PppIp) {
    DWORD need = sizeof(RASPPPIPW_LOCAL);
    if (!buf || *pcb < need) {
      *pcb = need;
      RtlReleaseSRWLockShared(&g_ras_lock);
      return RAS_ERR_BUFFER_TOO_SMALL;
    }

    RASPPPIPW_LOCAL *ip = buf;
    if (ip->dwSize < need) {
      RtlReleaseSRWLockShared(&g_ras_lock);
      return RAS_ERR_INVALID_SIZE;
    }

    ip->dwError = ERROR_SUCCESS;
    lstrcpynW(ip->szIpAddress, c->IpAddress, 16);
    lstrcpynW(ip->szServerIpAddress, c->ServerIpAddress, 16);
    *pcb = need;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_SUCCESS;
  }

  if (projection == RASP_PppIpv6) {
    DWORD need = sizeof(RASPPPIPV6_LOCAL);
    if (!buf || *pcb < need) {
      *pcb = need;
      RtlReleaseSRWLockShared(&g_ras_lock);
      return RAS_ERR_BUFFER_TOO_SMALL;
    }

    RASPPPIPV6_LOCAL *ip6 = buf;
    if (ip6->dwSize < need) {
      RtlReleaseSRWLockShared(&g_ras_lock);
      return RAS_ERR_INVALID_SIZE;
    }

    memset(ip6->bLocalInterfaceIdentifier, 0, 8u);
    memset(ip6->bPeerInterfaceIdentifier, 0, 8u);
    ip6->bLocalInterfaceIdentifier[7] = 2u;
    ip6->bPeerInterfaceIdentifier[7] = 1u;
    ip6->dwError = ERROR_SUCCESS;
    *pcb = need;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_SUCCESS;
  }

  RtlReleaseSRWLockShared(&g_ras_lock);
  return RAS_ERR_PROTOCOL_NOT_CONFIGURED;
}

DWORD WINAPI RasGetProjectionInfoA(
  HANDLE conn,
  DWORD projection,
  PVOID buf,
  LPDWORD pcb
)
{
  if (!pcb) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  if (!c) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  if (projection == RASP_PppIp) {
    DWORD need = sizeof(RASPPPIPA_LOCAL);
    if (!buf || *pcb < need) {
      *pcb = need;
      RtlReleaseSRWLockShared(&g_ras_lock);
      return RAS_ERR_BUFFER_TOO_SMALL;
    }

    RASPPPIPA_LOCAL *ip = buf;
    if (ip->dwSize < need) {
      RtlReleaseSRWLockShared(&g_ras_lock);
      return RAS_ERR_INVALID_SIZE;
    }

    ip->dwError = ERROR_SUCCESS;
    wide_to_ansi_buf(c->IpAddress, ip->szIpAddress, 16);
    wide_to_ansi_buf(c->ServerIpAddress, ip->szServerIpAddress, 16);
    *pcb = need;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_SUCCESS;
  }

  RtlReleaseSRWLockShared(&g_ras_lock);
  if (projection == RASP_PppIpv6) {
    return RasGetProjectionInfoW(conn, projection, buf, pcb);
  }

  return RAS_ERR_PROTOCOL_NOT_CONFIGURED;
}

DWORD WINAPI RasGetProjectionInfoEx(
  HANDLE conn,
  PVOID proj_info,
  LPDWORD size
)
{
  if (!size) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  if (!c) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  DWORD need = 64u;
  if (!proj_info || *size < need) {
    *size = need;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  DWORD *hdr = proj_info;
  DWORD ver = hdr[0];
  memset(proj_info, 0, need);
  hdr[0] = ver ? ver : 1u;
  hdr[1] = 1u;
  *size = need;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetNapStatus(HANDLE conn, PVOID nap_state)
{
  RASNAPSTATE_LOCAL *ns = nap_state;
  if (!ns || ns->dwSize < sizeof(RASNAPSTATE_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  if (!c) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  DWORD sz = ns->dwSize;
  *ns = c->NapState;
  ns->dwSize = sz;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetPCscf(PVOID pcscf_buf)
{
  if (!pcscf_buf) {
    return ERROR_INVALID_PARAMETER;
  }

  return ERROR_NOT_FOUND;
}

DWORD WINAPI RasEnumDevicesW(PVOID dev_info, LPDWORD bytes, LPDWORD count)
{
  if (!bytes || !count) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD elem_size = sizeof(RASDEVINFOW_LOCAL);
  if (dev_info) {
    if (*bytes < sizeof(DWORD)) {
      return RAS_ERR_INVALID_SIZE;
    }

    elem_size = *(const DWORD *)dev_info;
    if (elem_size < sizeof(RASDEVINFOW_LOCAL)) {
      return RAS_ERR_INVALID_SIZE;
    }
  }

  DWORD total = (DWORD)(sizeof(g_ras_devices) / sizeof(g_ras_devices[0]));
  DWORD needed = total * elem_size;
  if (!dev_info || *bytes < needed) {
    *bytes = needed;
    *count = total;
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  BYTE *dst = dev_info;
  for (DWORD i = 0; i < total; i++) {
    BYTE *slot = dst + (SIZE_T)i * elem_size;
    memset(slot, 0, elem_size);
    RASDEVINFOW_LOCAL *d = (RASDEVINFOW_LOCAL *)slot;
    d->dwSize = elem_size;
    lstrcpynW(d->szDeviceType, g_ras_devices[i].Type, 17);
    lstrcpynW(d->szDeviceName, g_ras_devices[i].Name, 129);
  }

  *bytes = needed;
  *count = total;
  return ERROR_SUCCESS;
}

DWORD WINAPI RasEnumDevicesA(PVOID dev_info, LPDWORD bytes, LPDWORD count)
{
  if (!bytes || !count) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD elem_size = sizeof(RASDEVINFOA_LOCAL);
  if (dev_info) {
    if (*bytes < sizeof(DWORD)) {
      return RAS_ERR_INVALID_SIZE;
    }

    elem_size = *(const DWORD *)dev_info;
    if (elem_size < sizeof(RASDEVINFOA_LOCAL)) {
      return RAS_ERR_INVALID_SIZE;
    }
  }

  DWORD total = (DWORD)(sizeof(g_ras_devices) / sizeof(g_ras_devices[0]));
  DWORD needed = total * elem_size;
  if (!dev_info || *bytes < needed) {
    *bytes = needed;
    *count = total;
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  BYTE *dst = dev_info;
  for (DWORD i = 0; i < total; i++) {
    BYTE *slot = dst + (SIZE_T)i * elem_size;
    memset(slot, 0, elem_size);
    RASDEVINFOA_LOCAL *d = (RASDEVINFOA_LOCAL *)slot;
    d->dwSize = elem_size;
    wide_to_ansi_buf(g_ras_devices[i].Type, d->szDeviceType, 17);
    wide_to_ansi_buf(g_ras_devices[i].Name, d->szDeviceName, 129);
  }

  *bytes = needed;
  *count = total;
  return ERROR_SUCCESS;
}

static DWORD get_country_info_impl(PVOID info, LPDWORD size, BOOL wide)
{
  if (!size) {
    return ERROR_INVALID_PARAMETER;
  }

  RASCTRYINFO_LOCAL *ci = info;
  if (ci && (*size < sizeof(RASCTRYINFO_LOCAL) ||
             ci->dwSize < sizeof(RASCTRYINFO_LOCAL))) {
    return RAS_ERR_INVALID_SIZE;
  }

  DWORD req_id = ci ? ci->dwCountryID : 1u;
  SIZE_T total = sizeof(g_ras_countries) / sizeof(g_ras_countries[0]);
  SIZE_T idx = 0u;
  BOOL found = FALSE;
  if (req_id == 0u) {
    found = TRUE;
    idx = 0u;
  }
  else {
    for (SIZE_T i = 0; i < total; i++) {
      if (g_ras_countries[i].Id == req_id) {
        idx = i;
        found = TRUE;
        break;
      }
    }
  }

  if (!found) {
    return ERROR_NOT_FOUND;
  }

  LPCWSTR name = g_ras_countries[idx].Name;
  DWORD name_bytes = wide
    ? (DWORD)((wcslen(name) + 1u) * sizeof(WCHAR))
    : (DWORD)(wcslen(name) + 1u);
  DWORD need = (DWORD)sizeof(RASCTRYINFO_LOCAL) + name_bytes;
  if (!ci || *size < need) {
    *size = need;
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  ci->dwCountryID = g_ras_countries[idx].Id;
  ci->dwNextCountryID = (idx + 1u < total) ? g_ras_countries[idx + 1u].Id : 0u;
  ci->dwCountryCode = g_ras_countries[idx].Code;
  ci->dwCountryNameOffset = sizeof(RASCTRYINFO_LOCAL);
  BYTE *name_dst = (BYTE *)ci + ci->dwCountryNameOffset;
  if (wide) {
    memcpy(name_dst, name, name_bytes);
  }
  else {
    wide_to_ansi_buf(name, (LPSTR)name_dst, (int)name_bytes);
  }

  *size = need;
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetCountryInfoW(PVOID info, LPDWORD size)
{
  return get_country_info_impl(info, size, TRUE);
}

DWORD WINAPI RasGetCountryInfoA(PVOID info, LPDWORD size)
{
  return get_country_info_impl(info, size, FALSE);
}

DWORD WINAPI RasValidateEntryNameW(LPCWSTR phonebook, LPCWSTR entry)
{
  if (!is_valid_entry_name_w(entry)) {
    return ERROR_INVALID_NAME;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  BOOL exists = find_entry_locked(phonebook, entry) != nullptr;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return exists ? ERROR_ALREADY_EXISTS : ERROR_SUCCESS;
}

DWORD WINAPI RasValidateEntryNameA(LPCSTR phonebook, LPCSTR entry)
{
  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  return RasValidateEntryNameW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257)
  );
}

DWORD WINAPI RasCreatePhonebookEntryW(HWND hwnd, LPCWSTR phonebook)
{
  (void)hwnd;
  if (phonebook && !*phonebook) {
    return ERROR_INVALID_PARAMETER;
  }
  RtlAcquireSRWLockShared(&g_ras_lock);
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_CANCELLED;
}

DWORD WINAPI RasCreatePhonebookEntryA(HWND hwnd, LPCSTR phonebook)
{
  WCHAR wpbk[MAX_PATH];
  return RasCreatePhonebookEntryW(
    hwnd, ansi_to_wide_buf(phonebook, wpbk, MAX_PATH)
  );
}

DWORD WINAPI RasEditPhonebookEntryW(
  HWND hwnd,
  LPCWSTR phonebook,
  LPCWSTR entry
)
{
  (void)hwnd;
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  BOOL found = find_entry_locked(phonebook, entry) != nullptr;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return found ? ERROR_CANCELLED : RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
}

DWORD WINAPI RasEditPhonebookEntryA(
  HWND hwnd,
  LPCSTR phonebook,
  LPCSTR entry
)
{
  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  return RasEditPhonebookEntryW(
    hwnd,
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257)
  );
}

DWORD WINAPI RasDeleteEntryW(LPCWSTR phonebook, LPCWSTR entry)
{
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  WCHAR pbk[MAX_PATH];
  lstrcpynW(pbk, e->Phonebook, MAX_PATH);
  free_entry_slot_allocs(e);
  e->InUse = FALSE;
  signal_entry_notify_locked(pbk, entry);
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasDeleteEntryA(LPCSTR phonebook, LPCSTR entry)
{
  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  return RasDeleteEntryW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257)
  );
}

DWORD WINAPI RasRenameEntryW(
  LPCWSTR phonebook,
  LPCWSTR old_entry,
  LPCWSTR new_entry
)
{
  if (!old_entry || !*old_entry || !is_valid_entry_name_w(new_entry)) {
    return ERROR_INVALID_NAME;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, old_entry);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  if (_wcsicmp(old_entry, new_entry) != 0 &&
      find_entry_locked(phonebook, new_entry)) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return ERROR_ALREADY_EXISTS;
  }

  lstrcpynW(e->EntryName, new_entry, 257);
  e->NameHash = hash_wstr_ci(new_entry);
  signal_entry_notify_locked(e->Phonebook, new_entry);
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasRenameEntryA(
  LPCSTR phonebook,
  LPCSTR old_entry,
  LPCSTR new_entry
)
{
  WCHAR wpbk[MAX_PATH];
  WCHAR wold[257];
  WCHAR wnew[257];
  return RasRenameEntryW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(old_entry, wold, 257),
    ansi_to_wide_buf(new_entry, wnew, 257)
  );
}

static void fill_rasentry_w(const RAS_PBK_ENTRY *src, RASENTRYW_LOCAL *dst)
{
  DWORD orig_size = dst->dwSize;
  RASENTRYW_LOCAL tmp;
  memset(&tmp, 0, sizeof(tmp));
  tmp.dwSize = orig_size;
  tmp.dwfOptions = src->Options;
  tmp.dwCountryID = src->CountryId;
  tmp.dwCountryCode = src->CountryCode;
  lstrcpynW(tmp.szAreaCode, src->AreaCode, 11);
  lstrcpynW(tmp.szLocalPhoneNumber, src->PhoneNumber, 129);
  memcpy(tmp.ipaddr, src->IpAddr, 4u);
  memcpy(tmp.ipaddrDns, src->IpAddrDns, 4u);
  memcpy(tmp.ipaddrDnsAlt, src->IpAddrDnsAlt, 4u);
  tmp.dwFrameSize = src->FrameSize;
  tmp.dwfNetProtocols = src->NetProtocols;
  tmp.dwFramingProtocol = src->FramingProtocol;
  lstrcpynW(tmp.szScript, src->Script, MAX_PATH);
  lstrcpynW(tmp.szAutodialDll, src->AutodialDll, MAX_PATH);
  lstrcpynW(tmp.szAutodialFunc, src->AutodialFunc, MAX_PATH);
  lstrcpynW(tmp.szDeviceType, src->DeviceType, 17);
  lstrcpynW(tmp.szDeviceName, src->DeviceName, 129);
  tmp.dwIdleDisconnectSeconds = src->IdleDisconnectSeconds;
  tmp.dwType = src->Type;
  tmp.dwEncryptionType = src->EncryptionType;
  tmp.guidId = src->Guid;
  lstrcpynW(tmp.szCustomDialDll, src->CustomDialDll, MAX_PATH);
  tmp.dwVpnStrategy = src->VpnStrategy;
  tmp.dwfOptions2 = src->Options2;
  tmp.dwfOptions3 = src->Options3;
  lstrcpynW(tmp.szDnsSuffix, src->DnsSuffix, 256);
  tmp.dwRedialCount = src->RedialCount;
  tmp.dwRedialPause = src->RedialPause;

  DWORD sub_cnt = 0u;
  for (DWORD i = 0; i < RAS_MAX_SUBENTRIES; i++) {
    if (src->SubEntries[i].InUse) {
      sub_cnt++;
    }
  }
  tmp.dwSubEntries = sub_cnt;

  DWORD copy_sz = orig_size < sizeof(tmp) ? orig_size : (DWORD)sizeof(tmp);
  memcpy(dst, &tmp, copy_sz);
  dst->dwSize = orig_size;
}

static void store_rasentry_w(RAS_PBK_ENTRY *dst, const RASENTRYW_LOCAL *src)
{
  RASENTRYW_LOCAL tmp;
  memset(&tmp, 0, sizeof(tmp));
  DWORD copy_sz = src->dwSize < sizeof(tmp) ? src->dwSize : (DWORD)sizeof(tmp);
  memcpy(&tmp, src, copy_sz);

  dst->Options = tmp.dwfOptions;
  dst->CountryId = tmp.dwCountryID;
  dst->CountryCode = tmp.dwCountryCode;
  lstrcpynW(dst->AreaCode, tmp.szAreaCode, 11);
  lstrcpynW(dst->PhoneNumber, tmp.szLocalPhoneNumber, 129);
  memcpy(dst->IpAddr, tmp.ipaddr, 4u);
  memcpy(dst->IpAddrDns, tmp.ipaddrDns, 4u);
  memcpy(dst->IpAddrDnsAlt, tmp.ipaddrDnsAlt, 4u);
  dst->FrameSize = tmp.dwFrameSize;
  dst->NetProtocols = tmp.dwfNetProtocols;
  dst->FramingProtocol = tmp.dwFramingProtocol;
  lstrcpynW(dst->Script, tmp.szScript, MAX_PATH);
  lstrcpynW(dst->AutodialDll, tmp.szAutodialDll, MAX_PATH);
  lstrcpynW(dst->AutodialFunc, tmp.szAutodialFunc, MAX_PATH);
  if (tmp.szDeviceType[0]) {
    lstrcpynW(dst->DeviceType, tmp.szDeviceType, 17);
  }
  if (tmp.szDeviceName[0]) {
    lstrcpynW(dst->DeviceName, tmp.szDeviceName, 129);
  }
  dst->IdleDisconnectSeconds = tmp.dwIdleDisconnectSeconds;
  dst->Type = tmp.dwType;
  dst->EncryptionType = tmp.dwEncryptionType;
  lstrcpynW(dst->CustomDialDll, tmp.szCustomDialDll, MAX_PATH);
  dst->VpnStrategy = tmp.dwVpnStrategy;
  dst->Options2 = tmp.dwfOptions2;
  dst->Options3 = tmp.dwfOptions3;
  lstrcpynW(dst->DnsSuffix, tmp.szDnsSuffix, 256);
  dst->RedialCount = tmp.dwRedialCount;
  dst->RedialPause = tmp.dwRedialPause;
}

static void fill_rasentry_a(const RAS_PBK_ENTRY *src, RASENTRYA_LOCAL *dst)
{
  DWORD orig_size = dst->dwSize;
  RASENTRYA_LOCAL tmp;
  memset(&tmp, 0, sizeof(tmp));
  tmp.dwSize = orig_size;
  tmp.dwfOptions = src->Options;
  tmp.dwCountryID = src->CountryId;
  tmp.dwCountryCode = src->CountryCode;
  wide_to_ansi_buf(src->AreaCode, tmp.szAreaCode, 11);
  wide_to_ansi_buf(src->PhoneNumber, tmp.szLocalPhoneNumber, 129);
  memcpy(tmp.ipaddr, src->IpAddr, 4u);
  memcpy(tmp.ipaddrDns, src->IpAddrDns, 4u);
  memcpy(tmp.ipaddrDnsAlt, src->IpAddrDnsAlt, 4u);
  tmp.dwFrameSize = src->FrameSize;
  tmp.dwfNetProtocols = src->NetProtocols;
  tmp.dwFramingProtocol = src->FramingProtocol;
  wide_to_ansi_buf(src->Script, tmp.szScript, MAX_PATH);
  wide_to_ansi_buf(src->AutodialDll, tmp.szAutodialDll, MAX_PATH);
  wide_to_ansi_buf(src->AutodialFunc, tmp.szAutodialFunc, MAX_PATH);
  wide_to_ansi_buf(src->DeviceType, tmp.szDeviceType, 17);
  wide_to_ansi_buf(src->DeviceName, tmp.szDeviceName, 129);
  tmp.dwIdleDisconnectSeconds = src->IdleDisconnectSeconds;
  tmp.dwType = src->Type;
  tmp.dwEncryptionType = src->EncryptionType;
  tmp.guidId = src->Guid;
  wide_to_ansi_buf(src->CustomDialDll, tmp.szCustomDialDll, MAX_PATH);
  tmp.dwVpnStrategy = src->VpnStrategy;
  tmp.dwfOptions2 = src->Options2;
  tmp.dwfOptions3 = src->Options3;
  wide_to_ansi_buf(src->DnsSuffix, tmp.szDnsSuffix, 256);
  tmp.dwRedialCount = src->RedialCount;
  tmp.dwRedialPause = src->RedialPause;

  DWORD copy_sz = orig_size < sizeof(tmp) ? orig_size : (DWORD)sizeof(tmp);
  memcpy(dst, &tmp, copy_sz);
  dst->dwSize = orig_size;
}

static void store_rasentry_a(RAS_PBK_ENTRY *dst, const RASENTRYA_LOCAL *src)
{
  RASENTRYA_LOCAL tmp;
  memset(&tmp, 0, sizeof(tmp));
  DWORD copy_sz = src->dwSize < sizeof(tmp) ? src->dwSize : (DWORD)sizeof(tmp);
  memcpy(&tmp, src, copy_sz);

  dst->Options = tmp.dwfOptions;
  dst->CountryId = tmp.dwCountryID;
  dst->CountryCode = tmp.dwCountryCode;
  ansi_to_wide_buf(tmp.szAreaCode, dst->AreaCode, 11);
  ansi_to_wide_buf(tmp.szLocalPhoneNumber, dst->PhoneNumber, 129);
  memcpy(dst->IpAddr, tmp.ipaddr, 4u);
  memcpy(dst->IpAddrDns, tmp.ipaddrDns, 4u);
  memcpy(dst->IpAddrDnsAlt, tmp.ipaddrDnsAlt, 4u);
  dst->FrameSize = tmp.dwFrameSize;
  dst->NetProtocols = tmp.dwfNetProtocols;
  dst->FramingProtocol = tmp.dwFramingProtocol;
  ansi_to_wide_buf(tmp.szScript, dst->Script, MAX_PATH);
  ansi_to_wide_buf(tmp.szAutodialDll, dst->AutodialDll, MAX_PATH);
  ansi_to_wide_buf(tmp.szAutodialFunc, dst->AutodialFunc, MAX_PATH);
  if (tmp.szDeviceType[0]) {
    ansi_to_wide_buf(tmp.szDeviceType, dst->DeviceType, 17);
  }
  if (tmp.szDeviceName[0]) {
    ansi_to_wide_buf(tmp.szDeviceName, dst->DeviceName, 129);
  }
  dst->IdleDisconnectSeconds = tmp.dwIdleDisconnectSeconds;
  dst->Type = tmp.dwType;
  dst->EncryptionType = tmp.dwEncryptionType;
  ansi_to_wide_buf(tmp.szCustomDialDll, dst->CustomDialDll, MAX_PATH);
  dst->VpnStrategy = tmp.dwVpnStrategy;
  dst->Options2 = tmp.dwfOptions2;
  dst->Options3 = tmp.dwfOptions3;
  ansi_to_wide_buf(tmp.szDnsSuffix, dst->DnsSuffix, 256);
  dst->RedialCount = tmp.dwRedialCount;
  dst->RedialPause = tmp.dwRedialPause;
}

static const RAS_PBK_ENTRY g_default_pbk_entry = {
  .DeviceType = L"vpn",
  .DeviceName = L"WAN Miniport (IKEv2)",
  .CountryId = 1u,
  .CountryCode = 1u,
  .FramingProtocol = 1u,
  .NetProtocols = 4u,
  .Type = 2u,
};

DWORD WINAPI RasGetEntryPropertiesW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID ras_entry,
  LPDWORD entry_size,
  PBYTE dev_info,
  LPDWORD dev_info_size
)
{
  if (!entry_size) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD need = (DWORD)sizeof(RASENTRYW_LOCAL);
  if (!ras_entry || *entry_size < sizeof(DWORD)) {
    *entry_size = need;
    if (dev_info_size) {
      *dev_info_size = 0u;
    }
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  RASENTRYW_LOCAL *re = ras_entry;
  if (re->dwSize < sizeof(DWORD)) {
    return RAS_ERR_INVALID_SIZE;
  }

  if (!entry || !*entry) {
    fill_rasentry_w(&g_default_pbk_entry, re);
    *entry_size = re->dwSize;
    if (dev_info_size) {
      *dev_info_size = 0u;
    }
    return ERROR_SUCCESS;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  if (*entry_size < re->dwSize) {
    *entry_size = re->dwSize;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  fill_rasentry_w(e, re);
  *entry_size = re->dwSize;
  if (dev_info_size) {
    if (e->DeviceConfigSize > 0u) {
      if (!dev_info || *dev_info_size < e->DeviceConfigSize) {
        *dev_info_size = e->DeviceConfigSize;
        RtlReleaseSRWLockShared(&g_ras_lock);
        return RAS_ERR_BUFFER_TOO_SMALL;
      }
      memcpy(dev_info, e->DeviceConfig, e->DeviceConfigSize);
    }
    *dev_info_size = e->DeviceConfigSize;
  }
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetEntryPropertiesA(
  LPCSTR phonebook,
  LPCSTR entry,
  PVOID ras_entry,
  LPDWORD entry_size,
  PBYTE dev_info,
  LPDWORD dev_info_size
)
{
  if (!entry_size) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD need = (DWORD)sizeof(RASENTRYA_LOCAL);
  if (!ras_entry || *entry_size < sizeof(DWORD)) {
    *entry_size = need;
    if (dev_info_size) {
      *dev_info_size = 0u;
    }
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  RASENTRYA_LOCAL *re = ras_entry;
  if (re->dwSize < sizeof(DWORD)) {
    return RAS_ERR_INVALID_SIZE;
  }

  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  LPCWSTR pbk = ansi_to_wide_buf(phonebook, wpbk, MAX_PATH);
  LPCWSTR ent = ansi_to_wide_buf(entry, went, 257);

  if (!ent || !*ent) {
    fill_rasentry_a(&g_default_pbk_entry, re);
    *entry_size = re->dwSize;
    if (dev_info_size) {
      *dev_info_size = 0u;
    }
    return ERROR_SUCCESS;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(pbk, ent);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  fill_rasentry_a(e, re);
  *entry_size = re->dwSize;
  if (dev_info_size) {
    if (e->DeviceConfigSize > 0u && dev_info &&
        *dev_info_size >= e->DeviceConfigSize) {
      memcpy(dev_info, e->DeviceConfig, e->DeviceConfigSize);
    }
    *dev_info_size = e->DeviceConfigSize;
  }
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetEntryPropertiesW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID ras_entry,
  DWORD entry_size,
  PBYTE dev_info,
  DWORD dev_info_size
)
{
  if (!is_valid_entry_name_w(entry)) {
    return ERROR_INVALID_NAME;
  }

  RASENTRYW_LOCAL *re = ras_entry;
  if (!re || entry_size < sizeof(DWORD) || re->dwSize < sizeof(DWORD)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = alloc_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  store_rasentry_w(e, re);
  if (dev_info && dev_info_size > 0u) {
    BYTE *copy = HeapAlloc(GetProcessHeap(), 0, dev_info_size);
    if (copy) {
      memcpy(copy, dev_info, dev_info_size);
      if (e->DeviceConfig) {
        HeapFree(GetProcessHeap(), 0, e->DeviceConfig);
      }
      e->DeviceConfig = copy;
      e->DeviceConfigSize = dev_info_size;
    }
  }

  signal_entry_notify_locked(e->Phonebook, entry);
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetEntryPropertiesA(
  LPCSTR phonebook,
  LPCSTR entry,
  PVOID ras_entry,
  DWORD entry_size,
  PBYTE dev_info,
  DWORD dev_info_size
)
{
  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  LPCWSTR pbk = ansi_to_wide_buf(phonebook, wpbk, MAX_PATH);
  LPCWSTR ent = ansi_to_wide_buf(entry, went, 257);
  if (!is_valid_entry_name_w(ent)) {
    return ERROR_INVALID_NAME;
  }

  RASENTRYA_LOCAL *re = ras_entry;
  if (!re || entry_size < sizeof(DWORD) || re->dwSize < sizeof(DWORD)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = alloc_entry_locked(pbk, ent);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  store_rasentry_a(e, re);
  if (dev_info && dev_info_size > 0u) {
    BYTE *copy = HeapAlloc(GetProcessHeap(), 0, dev_info_size);
    if (copy) {
      memcpy(copy, dev_info, dev_info_size);
      if (e->DeviceConfig) {
        HeapFree(GetProcessHeap(), 0, e->DeviceConfig);
      }
      e->DeviceConfig = copy;
      e->DeviceConfigSize = dev_info_size;
    }
  }

  signal_entry_notify_locked(e->Phonebook, ent);
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetSubEntryPropertiesW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  DWORD sub_entry,
  PVOID sub_buf,
  LPDWORD sub_size,
  PBYTE dev_cfg,
  LPDWORD dev_cfg_size
)
{
  if (!entry || !*entry || !sub_size ||
      sub_entry == 0u || sub_entry > RAS_MAX_SUBENTRIES) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD need = (DWORD)sizeof(RASSUBENTRYW_LOCAL);
  if (!sub_buf || *sub_size < need) {
    *sub_size = need;
    if (dev_cfg_size) {
      *dev_cfg_size = 0u;
    }
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  RASSUBENTRYW_LOCAL *se = sub_buf;
  if (se->dwSize < need) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e || !e->SubEntries[sub_entry - 1u].InUse) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  RAS_SUBENTRY_SLOT *s = &e->SubEntries[sub_entry - 1u];
  se->dwfFlags = s->Flags;
  lstrcpynW(se->szDeviceType, s->DeviceType, 17);
  lstrcpynW(se->szDeviceName, s->DeviceName, 129);
  lstrcpynW(se->szLocalPhoneNumber, s->PhoneNumber, 129);
  se->dwAlternateOffset = 0u;
  *sub_size = need;
  if (dev_cfg_size) {
    if (s->DeviceConfigSize > 0u) {
      if (!dev_cfg || *dev_cfg_size < s->DeviceConfigSize) {
        *dev_cfg_size = s->DeviceConfigSize;
        RtlReleaseSRWLockShared(&g_ras_lock);
        return RAS_ERR_BUFFER_TOO_SMALL;
      }
      memcpy(dev_cfg, s->DeviceConfig, s->DeviceConfigSize);
    }
    *dev_cfg_size = s->DeviceConfigSize;
  }
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetSubEntryPropertiesA(
  LPCSTR phonebook,
  LPCSTR entry,
  DWORD sub_entry,
  PVOID sub_buf,
  LPDWORD sub_size,
  PBYTE dev_cfg,
  LPDWORD dev_cfg_size
)
{
  if (!entry || !*entry || !sub_size ||
      sub_entry == 0u || sub_entry > RAS_MAX_SUBENTRIES) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD need = (DWORD)sizeof(RASSUBENTRYA_LOCAL);
  if (!sub_buf || *sub_size < need) {
    *sub_size = need;
    if (dev_cfg_size) {
      *dev_cfg_size = 0u;
    }
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  RASSUBENTRYA_LOCAL *sea = sub_buf;
  if (sea->dwSize < need) {
    return RAS_ERR_INVALID_SIZE;
  }

  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  RASSUBENTRYW_LOCAL sew;
  memset(&sew, 0, sizeof(sew));
  sew.dwSize = sizeof(sew);
  DWORD wsz = sizeof(sew);
  DWORD rc = RasGetSubEntryPropertiesW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257),
    sub_entry, &sew, &wsz, dev_cfg, dev_cfg_size
  );
  if (rc != ERROR_SUCCESS) {
    return rc;
  }

  sea->dwfFlags = sew.dwfFlags;
  wide_to_ansi_buf(sew.szDeviceType, sea->szDeviceType, 17);
  wide_to_ansi_buf(sew.szDeviceName, sea->szDeviceName, 129);
  wide_to_ansi_buf(sew.szLocalPhoneNumber, sea->szLocalPhoneNumber, 129);
  sea->dwAlternateOffset = 0u;
  *sub_size = need;
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetSubEntryPropertiesW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  DWORD sub_entry,
  PVOID sub_buf,
  DWORD sub_size,
  PBYTE dev_cfg,
  DWORD dev_cfg_size
)
{
  if (!entry || !*entry || !sub_buf ||
      sub_entry == 0u || sub_entry > RAS_MAX_SUBENTRIES) {
    return ERROR_INVALID_PARAMETER;
  }

  RASSUBENTRYW_LOCAL *se = sub_buf;
  if (sub_size < sizeof(RASSUBENTRYW_LOCAL) ||
      se->dwSize < sizeof(RASSUBENTRYW_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  RAS_SUBENTRY_SLOT *s = &e->SubEntries[sub_entry - 1u];
  s->InUse = TRUE;
  s->Flags = se->dwfFlags;
  lstrcpynW(s->DeviceType, se->szDeviceType, 17);
  lstrcpynW(s->DeviceName, se->szDeviceName, 129);
  lstrcpynW(s->PhoneNumber, se->szLocalPhoneNumber, 129);
  if (dev_cfg && dev_cfg_size > 0u) {
    BYTE *copy = HeapAlloc(GetProcessHeap(), 0, dev_cfg_size);
    if (copy) {
      memcpy(copy, dev_cfg, dev_cfg_size);
      if (s->DeviceConfig) {
        HeapFree(GetProcessHeap(), 0, s->DeviceConfig);
      }
      s->DeviceConfig = copy;
      s->DeviceConfigSize = dev_cfg_size;
    }
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetSubEntryPropertiesA(
  LPCSTR phonebook,
  LPCSTR entry,
  DWORD sub_entry,
  PVOID sub_buf,
  DWORD sub_size,
  PBYTE dev_cfg,
  DWORD dev_cfg_size
)
{
  if (!sub_buf || sub_size < sizeof(RASSUBENTRYA_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RASSUBENTRYA_LOCAL *sea = sub_buf;
  RASSUBENTRYW_LOCAL sew;
  memset(&sew, 0, sizeof(sew));
  sew.dwSize = sizeof(sew);
  sew.dwfFlags = sea->dwfFlags;
  ansi_to_wide_buf(sea->szDeviceType, sew.szDeviceType, 17);
  ansi_to_wide_buf(sea->szDeviceName, sew.szDeviceName, 129);
  ansi_to_wide_buf(sea->szLocalPhoneNumber, sew.szLocalPhoneNumber, 129);

  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  return RasSetSubEntryPropertiesW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257),
    sub_entry, &sew, sizeof(sew), dev_cfg, dev_cfg_size
  );
}

DWORD WINAPI RasDeleteSubEntryW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  DWORD sub_entry
)
{
  if (!entry || !*entry || sub_entry == 0u || sub_entry > RAS_MAX_SUBENTRIES) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e || !e->SubEntries[sub_entry - 1u].InUse) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  RAS_SUBENTRY_SLOT *s = &e->SubEntries[sub_entry - 1u];
  if (s->DeviceConfig) {
    HeapFree(GetProcessHeap(), 0, s->DeviceConfig);
    s->DeviceConfig = nullptr;
    s->DeviceConfigSize = 0u;
  }
  s->InUse = FALSE;
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasDeleteSubEntryA(
  LPCSTR phonebook,
  LPCSTR entry,
  DWORD sub_entry
)
{
  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  return RasDeleteSubEntryW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257),
    sub_entry
  );
}

DWORD WINAPI RasGetEntryAdvancedProperties(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID *out_props,
  LPDWORD out_size
)
{
  if (!entry || !*entry || !out_props) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_props = nullptr;
  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  DWORD sz = e->AdvancedPropsSize ? e->AdvancedPropsSize : 64u;
  BYTE *copy = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sz);
  if (!copy) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  if (e->AdvancedProps && e->AdvancedPropsSize > 0u) {
    memcpy(copy, e->AdvancedProps, e->AdvancedPropsSize);
  }
  *out_props = copy;
  if (out_size) {
    *out_size = sz;
  }
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetEntryAdvancedProperties(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID props,
  DWORD size
)
{
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  if (e->AdvancedProps) {
    HeapFree(GetProcessHeap(), 0, e->AdvancedProps);
    e->AdvancedProps = nullptr;
    e->AdvancedPropsSize = 0u;
  }

  if (props && size > 0u) {
    BYTE *copy = HeapAlloc(GetProcessHeap(), 0, size);
    if (!copy) {
      RtlReleaseSRWLockExclusive(&g_ras_lock);
      return ERROR_NOT_ENOUGH_MEMORY;
    }
    memcpy(copy, props, size);
    e->AdvancedProps = copy;
    e->AdvancedPropsSize = size;
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasFreeEntryAdvancedProperties(PVOID props)
{
  if (props) {
    HeapFree(GetProcessHeap(), 0, props);
  }

  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetEntryDialParamsW(
  LPCWSTR phonebook,
  PVOID dial_params,
  LPBOOL has_password
)
{
  RASDIALPARAMSW_LOCAL *dp = dial_params;
  if (!dp || !has_password) {
    return ERROR_INVALID_PARAMETER;
  }

  if (dp->dwSize < sizeof(RASDIALPARAMSW_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, dp->szEntryName);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  lstrcpynW(dp->szPhoneNumber, e->PhoneNumber, 129);
  lstrcpynW(dp->szCallbackNumber, e->CallbackNumber, 129);
  lstrcpynW(dp->szUserName, e->UserName, 257);
  lstrcpynW(dp->szPassword, e->HasPassword ? e->Password : L"", 257);
  lstrcpynW(dp->szDomain, e->Domain, 16);
  *has_password = e->HasPassword;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetEntryDialParamsA(
  LPCSTR phonebook,
  PVOID dial_params,
  LPBOOL has_password
)
{
  RASDIALPARAMSA_LOCAL *dpa = dial_params;
  if (!dpa || !has_password) {
    return ERROR_INVALID_PARAMETER;
  }

  if (dpa->dwSize < sizeof(RASDIALPARAMSA_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  WCHAR wpbk[MAX_PATH];
  RASDIALPARAMSW_LOCAL dpw;
  memset(&dpw, 0, sizeof(dpw));
  dpw.dwSize = sizeof(dpw);
  ansi_to_wide_buf(dpa->szEntryName, dpw.szEntryName, 257);
  DWORD rc = RasGetEntryDialParamsW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH), &dpw, has_password
  );
  if (rc != ERROR_SUCCESS) {
    return rc;
  }

  wide_to_ansi_buf(dpw.szPhoneNumber, dpa->szPhoneNumber, 129);
  wide_to_ansi_buf(dpw.szCallbackNumber, dpa->szCallbackNumber, 129);
  wide_to_ansi_buf(dpw.szUserName, dpa->szUserName, 257);
  wide_to_ansi_buf(dpw.szPassword, dpa->szPassword, 257);
  wide_to_ansi_buf(dpw.szDomain, dpa->szDomain, 16);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetEntryDialParamsW(
  LPCWSTR phonebook,
  PVOID dial_params,
  BOOL remove_password
)
{
  RASDIALPARAMSW_LOCAL *dp = dial_params;
  if (!dp) {
    return ERROR_INVALID_PARAMETER;
  }

  if (dp->dwSize < sizeof(RASDIALPARAMSW_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, dp->szEntryName);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  lstrcpynW(e->PhoneNumber, dp->szPhoneNumber, 129);
  lstrcpynW(e->CallbackNumber, dp->szCallbackNumber, 129);
  lstrcpynW(e->UserName, dp->szUserName, 257);
  lstrcpynW(e->Domain, dp->szDomain, 16);
  if (remove_password) {
    e->Password[0] = 0;
    e->HasPassword = FALSE;
  }
  else {
    lstrcpynW(e->Password, dp->szPassword, 257);
    e->HasPassword = (dp->szPassword[0] != 0);
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetEntryDialParamsA(
  LPCSTR phonebook,
  PVOID dial_params,
  BOOL remove_password
)
{
  RASDIALPARAMSA_LOCAL *dpa = dial_params;
  if (!dpa) {
    return ERROR_INVALID_PARAMETER;
  }

  if (dpa->dwSize < sizeof(RASDIALPARAMSA_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  WCHAR wpbk[MAX_PATH];
  RASDIALPARAMSW_LOCAL dpw;
  memset(&dpw, 0, sizeof(dpw));
  dpw.dwSize = sizeof(dpw);
  ansi_to_wide_buf(dpa->szEntryName, dpw.szEntryName, 257);
  ansi_to_wide_buf(dpa->szPhoneNumber, dpw.szPhoneNumber, 129);
  ansi_to_wide_buf(dpa->szCallbackNumber, dpw.szCallbackNumber, 129);
  ansi_to_wide_buf(dpa->szUserName, dpw.szUserName, 257);
  ansi_to_wide_buf(dpa->szPassword, dpw.szPassword, 257);
  ansi_to_wide_buf(dpa->szDomain, dpw.szDomain, 16);
  return RasSetEntryDialParamsW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH), &dpw, remove_password
  );
}

DWORD WINAPI RasGetCredentialsW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID creds_ptr
)
{
  RASCREDENTIALSW_LOCAL *cr = creds_ptr;
  if (!entry || !*entry || !cr) {
    return ERROR_INVALID_PARAMETER;
  }

  if (cr->dwSize < sizeof(RASCREDENTIALSW_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  DWORD mask = cr->dwMask;
  if (mask & RAS_CM_UserName) {
    lstrcpynW(cr->szUserName, e->UserName, 257);
  }
  if (mask & RAS_CM_Password) {
    lstrcpynW(cr->szPassword, e->HasPassword ? e->Password : L"", 257);
  }
  if (mask & RAS_CM_Domain) {
    lstrcpynW(cr->szDomain, e->Domain, 16);
  }
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetCredentialsA(
  LPCSTR phonebook,
  LPCSTR entry,
  PVOID creds_ptr
)
{
  RASCREDENTIALSA_LOCAL *cra = creds_ptr;
  if (!entry || !*entry || !cra) {
    return ERROR_INVALID_PARAMETER;
  }

  if (cra->dwSize < sizeof(RASCREDENTIALSA_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  RASCREDENTIALSW_LOCAL crw;
  memset(&crw, 0, sizeof(crw));
  crw.dwSize = sizeof(crw);
  crw.dwMask = cra->dwMask;
  DWORD rc = RasGetCredentialsW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257),
    &crw
  );
  if (rc != ERROR_SUCCESS) {
    return rc;
  }

  if (cra->dwMask & RAS_CM_UserName) {
    wide_to_ansi_buf(crw.szUserName, cra->szUserName, 257);
  }
  if (cra->dwMask & RAS_CM_Password) {
    wide_to_ansi_buf(crw.szPassword, cra->szPassword, 257);
  }
  if (cra->dwMask & RAS_CM_Domain) {
    wide_to_ansi_buf(crw.szDomain, cra->szDomain, 16);
  }
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetCredentialsW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID creds_ptr,
  BOOL clear_creds
)
{
  RASCREDENTIALSW_LOCAL *cr = creds_ptr;
  if (!entry || !*entry || (!clear_creds && !cr)) {
    return ERROR_INVALID_PARAMETER;
  }

  if (cr && cr->dwSize < sizeof(RASCREDENTIALSW_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  if (clear_creds) {
    e->UserName[0] = 0;
    e->Password[0] = 0;
    e->Domain[0] = 0;
    e->HasPassword = FALSE;
  }
  else {
    DWORD mask = cr->dwMask;
    if (mask & RAS_CM_UserName) {
      lstrcpynW(e->UserName, cr->szUserName, 257);
    }
    if (mask & RAS_CM_Password) {
      lstrcpynW(e->Password, cr->szPassword, 257);
      e->HasPassword = (cr->szPassword[0] != 0);
    }
    if (mask & RAS_CM_Domain) {
      lstrcpynW(e->Domain, cr->szDomain, 16);
    }
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetCredentialsA(
  LPCSTR phonebook,
  LPCSTR entry,
  PVOID creds_ptr,
  BOOL clear_creds
)
{
  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  RASCREDENTIALSW_LOCAL crw;
  RASCREDENTIALSW_LOCAL *pcrw = nullptr;
  if (creds_ptr) {
    RASCREDENTIALSA_LOCAL *cra = creds_ptr;
    if (cra->dwSize < sizeof(RASCREDENTIALSA_LOCAL)) {
      return RAS_ERR_INVALID_SIZE;
    }

    memset(&crw, 0, sizeof(crw));
    crw.dwSize = sizeof(crw);
    crw.dwMask = cra->dwMask;
    ansi_to_wide_buf(cra->szUserName, crw.szUserName, 257);
    ansi_to_wide_buf(cra->szPassword, crw.szPassword, 257);
    ansi_to_wide_buf(cra->szDomain, crw.szDomain, 16);
    pcrw = &crw;
  }

  return RasSetCredentialsW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257),
    pcrw, clear_creds
  );
}

DWORD WINAPI RasGetCustomAuthDataW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PBYTE buf,
  LPDWORD size
)
{
  if (!entry || !*entry || !size) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  if (e->CustomAuthSize == 0u) {
    *size = 0u;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_SUCCESS;
  }

  if (!buf || *size < e->CustomAuthSize) {
    *size = e->CustomAuthSize;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  memcpy(buf, e->CustomAuthData, e->CustomAuthSize);
  *size = e->CustomAuthSize;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetCustomAuthDataA(
  LPCSTR phonebook,
  LPCSTR entry,
  PBYTE buf,
  LPDWORD size
)
{
  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  return RasGetCustomAuthDataW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257),
    buf, size
  );
}

DWORD WINAPI RasSetCustomAuthDataW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PBYTE buf,
  DWORD size
)
{
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  if (e->CustomAuthData) {
    HeapFree(GetProcessHeap(), 0, e->CustomAuthData);
    e->CustomAuthData = nullptr;
    e->CustomAuthSize = 0u;
  }

  if (buf && size > 0u) {
    BYTE *copy = HeapAlloc(GetProcessHeap(), 0, size);
    if (!copy) {
      RtlReleaseSRWLockExclusive(&g_ras_lock);
      return ERROR_NOT_ENOUGH_MEMORY;
    }
    memcpy(copy, buf, size);
    e->CustomAuthData = copy;
    e->CustomAuthSize = size;
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetCustomAuthDataA(
  LPCSTR phonebook,
  LPCSTR entry,
  PBYTE buf,
  DWORD size
)
{
  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  return RasSetCustomAuthDataW(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257),
    buf, size
  );
}

DWORD WINAPI RasGetEapUserDataW(
  HANDLE token,
  LPCWSTR phonebook,
  LPCWSTR entry,
  PBYTE buf,
  LPDWORD size
)
{
  (void)token;
  if (!entry || !*entry || !size) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  if (e->EapUserDataSize == 0u) {
    *size = 0u;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_SUCCESS;
  }

  if (!buf || *size < e->EapUserDataSize) {
    *size = e->EapUserDataSize;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  memcpy(buf, e->EapUserData, e->EapUserDataSize);
  *size = e->EapUserDataSize;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetEapUserDataA(
  HANDLE token,
  LPCSTR phonebook,
  LPCSTR entry,
  PBYTE buf,
  LPDWORD size
)
{
  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  return RasGetEapUserDataW(
    token,
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257),
    buf, size
  );
}

DWORD WINAPI RasSetEapUserDataWEx(
  HANDLE token,
  LPCWSTR phonebook,
  LPCWSTR entry,
  PBYTE buf,
  DWORD size,
  DWORD flags
)
{
  (void)token;
  (void)flags;
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  if (e->EapUserData) {
    HeapFree(GetProcessHeap(), 0, e->EapUserData);
    e->EapUserData = nullptr;
    e->EapUserDataSize = 0u;
  }

  if (buf && size > 0u) {
    BYTE *copy = HeapAlloc(GetProcessHeap(), 0, size);
    if (!copy) {
      RtlReleaseSRWLockExclusive(&g_ras_lock);
      return ERROR_NOT_ENOUGH_MEMORY;
    }
    memcpy(copy, buf, size);
    e->EapUserData = copy;
    e->EapUserDataSize = size;
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetEapUserDataW(
  HANDLE token,
  LPCWSTR phonebook,
  LPCWSTR entry,
  PBYTE buf,
  DWORD size
)
{
  return RasSetEapUserDataWEx(token, phonebook, entry, buf, size, 0u);
}

DWORD WINAPI RasSetEapUserDataAEx(
  HANDLE token,
  LPCSTR phonebook,
  LPCSTR entry,
  PBYTE buf,
  DWORD size,
  DWORD flags
)
{
  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  return RasSetEapUserDataWEx(
    token,
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257),
    buf, size, flags
  );
}

DWORD WINAPI RasSetEapUserDataA(
  HANDLE token,
  LPCSTR phonebook,
  LPCSTR entry,
  PBYTE buf,
  DWORD size
)
{
  return RasSetEapUserDataAEx(token, phonebook, entry, buf, size, 0u);
}

DWORD WINAPI RasGetEapUserIdentityW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  DWORD flags,
  HWND hwnd,
  PVOID *out_identity
)
{
  (void)flags;
  (void)hwnd;
  if (!entry || !*entry || !out_identity) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_identity = nullptr;
  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  SIZE_T alloc_sz = sizeof(RASEAPUSERIDENTITYW_LOCAL) + e->EapUserDataSize;
  RASEAPUSERIDENTITYW_LOCAL *id = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, alloc_sz
  );
  if (!id) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  lstrcpynW(id->szUserName, e->UserName, 257);
  id->dwSizeofEapInfo = e->EapUserDataSize;
  if (e->EapUserData && e->EapUserDataSize > 0u) {
    memcpy(id->pbEapInfo, e->EapUserData, e->EapUserDataSize);
  }
  *out_identity = id;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetEapUserIdentityA(
  LPCSTR phonebook,
  LPCSTR entry,
  DWORD flags,
  HWND hwnd,
  PVOID *out_identity
)
{
  (void)flags;
  (void)hwnd;
  if (!entry || !*entry || !out_identity) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_identity = nullptr;
  WCHAR wpbk[MAX_PATH];
  WCHAR went[257];
  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(
    ansi_to_wide_buf(phonebook, wpbk, MAX_PATH),
    ansi_to_wide_buf(entry, went, 257)
  );
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  SIZE_T alloc_sz = sizeof(RASEAPUSERIDENTITYA_LOCAL) + e->EapUserDataSize;
  RASEAPUSERIDENTITYA_LOCAL *id = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, alloc_sz
  );
  if (!id) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  wide_to_ansi_buf(e->UserName, id->szUserName, 257);
  id->dwSizeofEapInfo = e->EapUserDataSize;
  if (e->EapUserData && e->EapUserDataSize > 0u) {
    memcpy(id->pbEapInfo, e->EapUserData, e->EapUserDataSize);
  }
  *out_identity = id;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

void WINAPI RasFreeEapUserIdentityW(PVOID identity)
{
  if (identity) {
    HeapFree(GetProcessHeap(), 0, identity);
  }
}

void WINAPI RasFreeEapUserIdentityA(PVOID identity)
{
  if (identity) {
    HeapFree(GetProcessHeap(), 0, identity);
  }
}

DWORD WINAPI RasInvokeEapUI(
  HANDLE conn,
  DWORD sub_entry,
  PVOID dial_ext,
  HWND hwnd
)
{
  (void)sub_entry;
  (void)dial_ext;
  (void)hwnd;
  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  RtlReleaseSRWLockShared(&g_ras_lock);
  if (!c) {
    return RAS_ERR_INVALID_HANDLE;
  }

  return ERROR_CANCELLED;
}

DWORD WINAPI RasSetOldPassword(HANDLE conn, LPCWSTR old_password)
{
  if (!old_password) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  if (!c) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  lstrcpynW(c->OldPassword, old_password, 257);
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

static DWORD enum_autodial_impl(
  PVOID addrs,
  LPDWORD bytes,
  LPDWORD count,
  BOOL wide
)
{
  if (!bytes || !count) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  DWORD total = 0u;
  DWORD str_bytes = 0u;
  for (DWORD i = 0; i < RAS_MAX_AUTODIAL; i++) {
    if (!g_ras_autodial[i].InUse) {
      continue;
    }

    total++;
    SIZE_T len = wcslen(g_ras_autodial[i].Address) + 1u;
    str_bytes += wide ? (DWORD)(len * sizeof(WCHAR)) : (DWORD)len;
  }

  DWORD ptr_bytes = total * (DWORD)sizeof(PVOID);
  DWORD needed = ptr_bytes + str_bytes;
  if (total > 0u && (!addrs || *bytes < needed)) {
    *bytes = needed;
    *count = total;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  if (total > 0u && addrs) {
    PVOID *ptrs = addrs;
    BYTE *cursor = (BYTE *)addrs + ptr_bytes;
    DWORD idx = 0u;
    for (DWORD i = 0; i < RAS_MAX_AUTODIAL; i++) {
      if (!g_ras_autodial[i].InUse) {
        continue;
      }

      ptrs[idx++] = cursor;
      SIZE_T len = wcslen(g_ras_autodial[i].Address) + 1u;
      if (wide) {
        memcpy(cursor, g_ras_autodial[i].Address, len * sizeof(WCHAR));
        cursor += len * sizeof(WCHAR);
      }
      else {
        wide_to_ansi_buf(g_ras_autodial[i].Address, (LPSTR)cursor, (int)len);
        cursor += len;
      }
    }
  }

  *bytes = needed;
  *count = total;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasEnumAutodialAddressesW(
  PVOID addrs,
  LPDWORD bytes,
  LPDWORD count
)
{
  return enum_autodial_impl(addrs, bytes, count, TRUE);
}

DWORD WINAPI RasEnumAutodialAddressesA(
  PVOID addrs,
  LPDWORD bytes,
  LPDWORD count
)
{
  return enum_autodial_impl(addrs, bytes, count, FALSE);
}

static RAS_AUTODIAL_SLOT *find_autodial_locked(LPCWSTR address)
{
  if (!address || !*address) {
    return nullptr;
  }

  for (DWORD i = 0; i < RAS_MAX_AUTODIAL; i++) {
    if (g_ras_autodial[i].InUse &&
        _wcsicmp(g_ras_autodial[i].Address, address) == 0) {
      return &g_ras_autodial[i];
    }
  }

  return nullptr;
}

DWORD WINAPI RasGetAutodialAddressW(
  LPCWSTR address,
  LPDWORD reserved,
  PVOID entries,
  LPDWORD bytes,
  LPDWORD count
)
{
  if (reserved || !address || !*address || !bytes || !count) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD elem_size = sizeof(RASAUTODIALENTRYW_LOCAL);
  if (entries) {
    if (*bytes < sizeof(DWORD)) {
      return RAS_ERR_INVALID_SIZE;
    }

    elem_size = *(const DWORD *)entries;
    if (elem_size < sizeof(RASAUTODIALENTRYW_LOCAL)) {
      return RAS_ERR_INVALID_SIZE;
    }
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_AUTODIAL_SLOT *slot = find_autodial_locked(address);
  if (!slot) {
    *bytes = 0u;
    *count = 0u;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_NOT_FOUND;
  }

  DWORD total = slot->EntryCount;
  DWORD needed = total * elem_size;
  if (total > 0u && (!entries || *bytes < needed)) {
    *bytes = needed;
    *count = total;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  BYTE *dst = entries;
  for (DWORD i = 0; i < total && dst; i++) {
    BYTE *p = dst + (SIZE_T)i * elem_size;
    memset(p, 0, elem_size);
    RASAUTODIALENTRYW_LOCAL *e = (RASAUTODIALENTRYW_LOCAL *)p;
    e->dwSize = elem_size;
    e->dwFlags = slot->Entries[i].Flags;
    e->dwDialingLocation = slot->Entries[i].DialingLocation;
    lstrcpynW(e->szEntry, slot->Entries[i].Entry, 257);
  }

  *bytes = needed;
  *count = total;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetAutodialAddressA(
  LPCSTR address,
  LPDWORD reserved,
  PVOID entries,
  LPDWORD bytes,
  LPDWORD count
)
{
  if (reserved || !address || !*address || !bytes || !count) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD elem_size = sizeof(RASAUTODIALENTRYA_LOCAL);
  if (entries) {
    if (*bytes < sizeof(DWORD)) {
      return RAS_ERR_INVALID_SIZE;
    }

    elem_size = *(const DWORD *)entries;
    if (elem_size < sizeof(RASAUTODIALENTRYA_LOCAL)) {
      return RAS_ERR_INVALID_SIZE;
    }
  }

  WCHAR waddr[257];
  ansi_to_wide_buf(address, waddr, 257);
  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_AUTODIAL_SLOT *slot = find_autodial_locked(waddr);
  if (!slot) {
    *bytes = 0u;
    *count = 0u;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_NOT_FOUND;
  }

  DWORD total = slot->EntryCount;
  DWORD needed = total * elem_size;
  if (total > 0u && (!entries || *bytes < needed)) {
    *bytes = needed;
    *count = total;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  BYTE *dst = entries;
  for (DWORD i = 0; i < total && dst; i++) {
    BYTE *p = dst + (SIZE_T)i * elem_size;
    memset(p, 0, elem_size);
    RASAUTODIALENTRYA_LOCAL *e = (RASAUTODIALENTRYA_LOCAL *)p;
    e->dwSize = elem_size;
    e->dwFlags = slot->Entries[i].Flags;
    e->dwDialingLocation = slot->Entries[i].DialingLocation;
    wide_to_ansi_buf(slot->Entries[i].Entry, e->szEntry, 257);
  }

  *bytes = needed;
  *count = total;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetAutodialAddressW(
  LPCWSTR address,
  DWORD reserved,
  PVOID entries,
  DWORD bytes,
  DWORD count
)
{
  if (reserved || !address || !*address) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_AUTODIAL_SLOT *slot = find_autodial_locked(address);
  if (!entries || count == 0u) {
    if (slot) {
      slot->InUse = FALSE;
    }
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return ERROR_SUCCESS;
  }

  if (bytes < sizeof(RASAUTODIALENTRYW_LOCAL)) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_INVALID_SIZE;
  }

  if (!slot) {
    for (DWORD i = 0; i < RAS_MAX_AUTODIAL; i++) {
      if (!g_ras_autodial[i].InUse) {
        slot = &g_ras_autodial[i];
        memset(slot, 0, sizeof(*slot));
        slot->InUse = TRUE;
        lstrcpynW(slot->Address, address, 257);
        break;
      }
    }
  }

  if (!slot) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD elem_size = *(const DWORD *)entries;
  if (elem_size < sizeof(RASAUTODIALENTRYW_LOCAL)) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_INVALID_SIZE;
  }

  DWORD n = count < RAS_MAX_AUTODIAL_ENTRIES ? count : RAS_MAX_AUTODIAL_ENTRIES;
  slot->EntryCount = n;
  const BYTE *src = entries;
  for (DWORD i = 0; i < n; i++) {
    const RASAUTODIALENTRYW_LOCAL *e =
      (const RASAUTODIALENTRYW_LOCAL *)(src + (SIZE_T)i * elem_size);
    slot->Entries[i].Flags = e->dwFlags;
    slot->Entries[i].DialingLocation = e->dwDialingLocation;
    lstrcpynW(slot->Entries[i].Entry, e->szEntry, 257);
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetAutodialAddressA(
  LPCSTR address,
  DWORD reserved,
  PVOID entries,
  DWORD bytes,
  DWORD count
)
{
  if (reserved || !address || !*address) {
    return ERROR_INVALID_PARAMETER;
  }

  WCHAR waddr[257];
  ansi_to_wide_buf(address, waddr, 257);
  if (!entries || count == 0u) {
    return RasSetAutodialAddressW(waddr, 0u, nullptr, 0u, 0u);
  }

  if (bytes < sizeof(RASAUTODIALENTRYA_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  DWORD elem_size = *(const DWORD *)entries;
  if (elem_size < sizeof(RASAUTODIALENTRYA_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  RASAUTODIALENTRYW_LOCAL tmp[RAS_MAX_AUTODIAL_ENTRIES];
  DWORD n = count < RAS_MAX_AUTODIAL_ENTRIES ? count : RAS_MAX_AUTODIAL_ENTRIES;
  const BYTE *src = entries;
  for (DWORD i = 0; i < n; i++) {
    const RASAUTODIALENTRYA_LOCAL *e =
      (const RASAUTODIALENTRYA_LOCAL *)(src + (SIZE_T)i * elem_size);
    memset(&tmp[i], 0, sizeof(tmp[i]));
    tmp[i].dwSize = sizeof(tmp[i]);
    tmp[i].dwFlags = e->dwFlags;
    tmp[i].dwDialingLocation = e->dwDialingLocation;
    ansi_to_wide_buf(e->szEntry, tmp[i].szEntry, 257);
  }

  return RasSetAutodialAddressW(
    waddr, 0u, tmp, n * (DWORD)sizeof(tmp[0]), n
  );
}

DWORD WINAPI RasGetAutodialEnableW(DWORD location, LPBOOL enabled)
{
  if (!enabled) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  *enabled = location < RAS_MAX_AUTODIAL_LOCS
    ? g_autodial_enabled[location]
    : FALSE;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetAutodialEnableA(DWORD location, LPBOOL enabled)
{
  return RasGetAutodialEnableW(location, enabled);
}

DWORD WINAPI RasSetAutodialEnableW(DWORD location, BOOL enabled)
{
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  if (location < RAS_MAX_AUTODIAL_LOCS) {
    g_autodial_enabled[location] = enabled ? TRUE : FALSE;
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetAutodialEnableA(DWORD location, BOOL enabled)
{
  return RasSetAutodialEnableW(location, enabled);
}

DWORD WINAPI RasGetAutodialParamW(DWORD key, PVOID value, LPDWORD size)
{
  if (!size) {
    return ERROR_INVALID_PARAMETER;
  }

  if (key >= RAS_MAX_AUTODIAL_PARAMS) {
    return ERROR_INVALID_PARAMETER;
  }

  if (!value || *size < sizeof(DWORD)) {
    *size = sizeof(DWORD);
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  *(DWORD *)value = g_autodial_params[key];
  *size = sizeof(DWORD);
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasGetAutodialParamA(DWORD key, PVOID value, LPDWORD size)
{
  return RasGetAutodialParamW(key, value, size);
}

DWORD WINAPI RasSetAutodialParamW(DWORD key, PVOID value, DWORD size)
{
  if (!value || size < sizeof(DWORD) || key >= RAS_MAX_AUTODIAL_PARAMS) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  g_autodial_params[key] = *(const DWORD *)value;
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetAutodialParamA(DWORD key, PVOID value, DWORD size)
{
  return RasSetAutodialParamW(key, value, size);
}

DWORD WINAPI RasAutodialAddressToNetwork(
  LPCWSTR address,
  LPWSTR network,
  LPDWORD cch
)
{
  if (!address || !*address || !cch) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_AUTODIAL_SLOT *slot = find_autodial_locked(address);
  if (!slot || slot->EntryCount == 0u) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_NOT_FOUND;
  }

  DWORD need = (DWORD)wcslen(slot->Entries[0].Entry) + 1u;
  if (!network || *cch < need) {
    *cch = need;
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  memcpy(network, slot->Entries[0].Entry, need * sizeof(WCHAR));
  *cch = need;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasAutodialEntryToNetwork(
  LPCWSTR entry,
  LPWSTR network,
  LPDWORD cch
)
{
  if (!entry || !*entry || !cch) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD need = (DWORD)wcslen(entry) + 1u;
  if (!network || *cch < need) {
    *cch = need;
    return RAS_ERR_BUFFER_TOO_SMALL;
  }

  memcpy(network, entry, need * sizeof(WCHAR));
  *cch = need;
  return ERROR_SUCCESS;
}

DWORD WINAPI RasAutoDialSharedConnection(void)
{
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  if (!g_has_shared_conn || !g_shared_conn_entry[0]) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return ERROR_NOT_FOUND;
  }

  HANDLE conn = nullptr;
  DWORD rc = create_connection_locked(
    g_shared_conn_pbk, g_shared_conn_entry, nullptr, FALSE, &conn
  );
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return rc;
}

DWORD WINAPI RasQuerySharedAutoDial(LPBOOL enabled)
{
  if (!enabled) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  *enabled = g_shared_autodial;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetSharedAutoDial(BOOL enabled)
{
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  g_shared_autodial = enabled ? TRUE : FALSE;
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasQuerySharedConnection(PVOID shared_conn)
{
  if (!shared_conn) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  BOOL has = g_has_shared_conn;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return has ? ERROR_SUCCESS : ERROR_NOT_FOUND;
}

DWORD WINAPI RasIsSharedConnection(PVOID shared_conn, LPBOOL is_shared)
{
  if (!shared_conn || !is_shared) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  *is_shared = g_has_shared_conn;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasQueryRedialOnLinkFailure(
  LPCWSTR phonebook,
  LPCWSTR entry,
  LPBOOL redial
)
{
  if (!entry || !*entry || !redial) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  *redial = (e->RedialCount > 0u) ? TRUE : FALSE;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

static RAS_SCRIPT_SLOT *find_script_locked(HANDLE h)
{
  ULONG_PTR raw = (ULONG_PTR)h;
  if (!h || (raw & 0xFFFF0000u) != RAS_SCRIPT_TAG) {
    return nullptr;
  }

  DWORD idx = (DWORD)(raw & 0x0Fu);
  RAS_SCRIPT_SLOT *s = &g_ras_scripts[idx];
  if (!s->InUse || s->Handle != h) {
    return nullptr;
  }

  return s;
}

DWORD WINAPI RasScriptInit(
  HANDLE port,
  LPCSTR script_path,
  LPCSTR user_name,
  LPCSTR password,
  DWORD flags,
  HANDLE event,
  HANDLE *out_script
)
{
  (void)user_name;
  (void)password;
  if (!out_script) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_script = nullptr;
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  for (DWORD i = 0; i < RAS_MAX_SCRIPTS; i++) {
    RAS_SCRIPT_SLOT *s = &g_ras_scripts[i];
    if (s->InUse) {
      continue;
    }

    memset(s, 0, sizeof(*s));
    s->InUse = TRUE;
    s->Handle = (HANDLE)(ULONG_PTR)(RAS_SCRIPT_TAG | i);
    s->Port = port;
    s->Event = event;
    s->Flags = flags;
    if (script_path) {
      ansi_to_wide_buf(script_path, s->ScriptPath, MAX_PATH);
    }
    strcpy(s->IpAddress, "0.0.0.0");
    *out_script = s->Handle;
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return ERROR_SUCCESS;
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_NOT_ENOUGH_MEMORY;
}

DWORD WINAPI RasScriptExecute(
  HANDLE script,
  PVOID recv_fn,
  PVOID send_fn,
  PVOID port_fn,
  LPDWORD out_result
)
{
  (void)recv_fn;
  (void)send_fn;
  (void)port_fn;
  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_SCRIPT_SLOT *s = find_script_locked(script);
  if (!s) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  if (out_result) {
    *out_result = 0u;
  }
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasScriptGetIpAddress(HANDLE script, LPSTR ip_buf)
{
  if (!ip_buf) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_SCRIPT_SLOT *s = find_script_locked(script);
  if (!s) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  strcpy(ip_buf, s->IpAddress);
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasScriptSend(HANDLE script, PBYTE buf, DWORD len)
{
  if (!buf && len > 0u) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_SCRIPT_SLOT *s = find_script_locked(script);
  if (!s) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  DWORD avail = sizeof(s->RecvBuf) - s->RecvLen;
  DWORD copy_n = len < avail ? len : avail;
  if (copy_n > 0u) {
    memcpy(s->RecvBuf + s->RecvLen, buf, copy_n);
    s->RecvLen += copy_n;
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasScriptReceive(HANDLE script, PBYTE buf, LPDWORD len)
{
  if (!len) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_SCRIPT_SLOT *s = find_script_locked(script);
  if (!s) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  DWORD copy_n = s->RecvLen < *len ? s->RecvLen : *len;
  if (buf && copy_n > 0u) {
    memcpy(buf, s->RecvBuf, copy_n);
    if (copy_n < s->RecvLen) {
      memmove(s->RecvBuf, s->RecvBuf + copy_n, s->RecvLen - copy_n);
    }
    s->RecvLen -= copy_n;
  }
  *len = copy_n;
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasScriptTerm(HANDLE script)
{
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_SCRIPT_SLOT *s = find_script_locked(script);
  if (!s) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  s->InUse = FALSE;
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI GetAutoTriggerProfileInfo(
  LPCWSTR phonebook,
  DWORD flags,
  LPCWSTR entry,
  DWORD info_type,
  PVOID out_buf,
  LPDWORD out_size
)
{
  (void)flags;
  (void)info_type;
  if (!entry || !*entry || !out_size) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  if (out_buf && *out_size >= sizeof(BOOL)) {
    *(BOOL *)out_buf = e->AutoTriggerEnabled;
  }
  *out_size = sizeof(BOOL);
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI IsActiveAutoTriggerConnectionEx(
  LPCWSTR phonebook,
  LPCWSTR entry,
  LPBOOL is_active,
  BOOL include_all,
  LPDWORD out_flags
)
{
  (void)include_all;
  if (!entry || !*entry || !is_active) {
    return ERROR_INVALID_PARAMETER;
  }

  *is_active = FALSE;
  if (out_flags) {
    *out_flags = 0u;
  }

  WCHAR pbk[MAX_PATH];
  resolve_pbk_path(phonebook, pbk);
  RtlAcquireSRWLockShared(&g_ras_lock);
  for (DWORD i = 0; i < RAS_MAX_CONNS; i++) {
    RAS_CONN_SLOT *c = &g_ras_conns[i];
    if (c->InUse && c->IsAutoTrigger &&
        _wcsicmp(c->EntryName, entry) == 0) {
      *is_active = TRUE;
      if (out_flags) {
        *out_flags = 1u;
      }
      break;
    }
  }
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI IsActiveAutoTriggerConnection(
  LPCWSTR phonebook,
  LPCWSTR entry,
  LPBOOL is_active,
  LPDWORD out_flags
)
{
  return IsActiveAutoTriggerConnectionEx(
    phonebook, entry, is_active, FALSE, out_flags
  );
}

DWORD WINAPI RasGetAutoTriggerConnectStatus(HANDLE conn, LPDWORD status)
{
  if (!status) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_CONN_SLOT *c = find_conn_locked(conn);
  if (!c) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  *status = c->State;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetAutoTriggerProfileEx(
  LPCWSTR phonebook,
  LPCWSTR entry,
  DWORD flags,
  PVOID profile,
  DWORD profile_size,
  BOOL enable,
  DWORD extra_flags
)
{
  (void)flags;
  (void)profile;
  (void)profile_size;
  (void)extra_flags;
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  e->AutoTriggerEnabled = enable ? TRUE : FALSE;
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasSetAutoTriggerProfile(
  LPCWSTR phonebook,
  LPCWSTR entry,
  DWORD flags,
  PVOID profile,
  DWORD profile_size,
  BOOL enable
)
{
  return RasSetAutoTriggerProfileEx(
    phonebook, entry, flags, profile, profile_size, enable, 0u
  );
}

DWORD WINAPI RasTriggerConnectionWithDetailsEx(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID dial_params,
  DWORD flags,
  PVOID notifier,
  HANDLE *out_conn,
  PVOID details,
  DWORD details_size,
  PVOID reserved1,
  PVOID reserved2
)
{
  (void)dial_params;
  (void)flags;
  (void)notifier;
  (void)details;
  (void)details_size;
  (void)reserved1;
  (void)reserved2;
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  HANDLE conn = nullptr;
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  DWORD rc = create_connection_locked(
    phonebook, entry, nullptr, TRUE, &conn
  );
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  if (rc == ERROR_SUCCESS && out_conn) {
    *out_conn = conn;
  }
  return rc;
}

DWORD WINAPI RasTriggerConnectionWithDetails(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID dial_params,
  DWORD flags,
  PVOID notifier,
  HANDLE *out_conn,
  PVOID details,
  DWORD details_size
)
{
  return RasTriggerConnectionWithDetailsEx(
    phonebook, entry, dial_params, flags, notifier, out_conn,
    details, details_size, nullptr, nullptr
  );
}

DWORD WINAPI RasTriggerConnectionEx(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID dial_params,
  DWORD flags,
  PVOID notifier,
  HANDLE *out_conn,
  PVOID reserved1,
  PVOID reserved2
)
{
  return RasTriggerConnectionWithDetailsEx(
    phonebook, entry, dial_params, flags, notifier, out_conn,
    nullptr, 0u, reserved1, reserved2
  );
}

DWORD WINAPI RasTriggerConnection(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID dial_params,
  DWORD flags,
  PVOID notifier,
  HANDLE *out_conn
)
{
  return RasTriggerConnectionWithDetailsEx(
    phonebook, entry, dial_params, flags, notifier, out_conn,
    nullptr, 0u, nullptr, nullptr
  );
}

DWORD WINAPI RasTriggerDisconnectionEx(HANDLE conn, DWORD flags)
{
  (void)flags;
  return RasHangUpW(conn);
}

DWORD WINAPI RasTriggerDisconnection(HANDLE conn, DWORD flags)
{
  return RasTriggerDisconnectionEx(conn, flags);
}

DWORD WINAPI RasHandleTriggerConnDisconnect(
  LPCWSTR phonebook,
  LPCWSTR entry,
  DWORD reason
)
{
  (void)phonebook;
  (void)reason;
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  for (DWORD i = 0; i < RAS_MAX_CONNS; i++) {
    RAS_CONN_SLOT *c = &g_ras_conns[i];
    if (c->InUse && _wcsicmp(c->EntryName, entry) == 0) {
      HANDLE h = c->Handle;
      c->State = RASCS_Disconnected;
      c->InUse = FALSE;
      signal_conn_notify_locked(h, RASCN_Disconnection);
    }
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasConfigUserProxySettingsW(LPCWSTR entry, PVOID proxy_cfg)
{
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PROXY_SLOT *slot = nullptr;
  for (DWORD i = 0; i < RAS_MAX_PROXIES; i++) {
    if (g_ras_proxies[i].InUse &&
        _wcsicmp(g_ras_proxies[i].EntryName, entry) == 0) {
      slot = &g_ras_proxies[i];
      break;
    }
  }

  if (!slot) {
    for (DWORD i = 0; i < RAS_MAX_PROXIES; i++) {
      if (!g_ras_proxies[i].InUse) {
        slot = &g_ras_proxies[i];
        memset(slot, 0, sizeof(*slot));
        slot->InUse = TRUE;
        lstrcpynW(slot->EntryName, entry, 257);
        break;
      }
    }
  }

  if (slot && proxy_cfg) {
    slot->Flags = *(const DWORD *)proxy_cfg;
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return slot ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
}

DWORD WINAPI RasSetPerConnectionProxy(
  LPCWSTR entry,
  DWORD flags,
  LPCWSTR proxy_server,
  LPCWSTR proxy_bypass,
  LPCWSTR auto_cfg_url,
  DWORD reserved1,
  DWORD reserved2
)
{
  (void)auto_cfg_url;
  (void)reserved1;
  (void)reserved2;
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PROXY_SLOT *slot = nullptr;
  for (DWORD i = 0; i < RAS_MAX_PROXIES; i++) {
    if (g_ras_proxies[i].InUse &&
        _wcsicmp(g_ras_proxies[i].EntryName, entry) == 0) {
      slot = &g_ras_proxies[i];
      break;
    }
  }

  if (!slot) {
    for (DWORD i = 0; i < RAS_MAX_PROXIES; i++) {
      if (!g_ras_proxies[i].InUse) {
        slot = &g_ras_proxies[i];
        memset(slot, 0, sizeof(*slot));
        slot->InUse = TRUE;
        lstrcpynW(slot->EntryName, entry, 257);
        break;
      }
    }
  }

  if (slot) {
    slot->Flags = flags;
    if (proxy_server) {
      lstrcpynW(slot->ProxyServer, proxy_server, 260);
    }
    if (proxy_bypass) {
      lstrcpynW(slot->ProxyBypass, proxy_bypass, 260);
    }
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return slot ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
}

DWORD WINAPI RasRestoreDefaultLegacyProxySettings(LPCWSTR entry)
{
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  for (DWORD i = 0; i < RAS_MAX_PROXIES; i++) {
    if (g_ras_proxies[i].InUse &&
        _wcsicmp(g_ras_proxies[i].EntryName, entry) == 0) {
      g_ras_proxies[i].InUse = FALSE;
      break;
    }
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasRegisterEntryChangeNotification(
  LPCWSTR phonebook,
  LPCWSTR entry,
  HANDLE event,
  DWORD flags,
  PVOID context,
  HANDLE *out_reg
)
{
  (void)context;
  if (!event || !out_reg) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_reg = nullptr;
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  for (DWORD i = 0; i < RAS_MAX_ENTRY_NOTIFIES; i++) {
    RAS_ENTRY_NOTIFY_SLOT *n = &g_ras_entry_notifies[i];
    if (n->InUse) {
      continue;
    }

    memset(n, 0, sizeof(*n));
    n->InUse = TRUE;
    n->Handle = (HANDLE)(ULONG_PTR)(RAS_NOTIFY_TAG | i);
    if (phonebook && *phonebook) {
      lstrcpynW(n->Phonebook, phonebook, MAX_PATH);
    }
    if (entry && *entry) {
      lstrcpynW(n->EntryName, entry, 257);
    }
    n->Event = event;
    n->Flags = flags;
    *out_reg = n->Handle;
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return ERROR_SUCCESS;
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_NOT_ENOUGH_MEMORY;
}

DWORD WINAPI RasUnregisterEntryChangeNotification(HANDLE reg)
{
  ULONG_PTR raw = (ULONG_PTR)reg;
  if (!reg || (raw & 0xFFFF0000u) != RAS_NOTIFY_TAG) {
    return RAS_ERR_INVALID_HANDLE;
  }

  DWORD idx = (DWORD)(raw & 0x1Fu);
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  if (!g_ras_entry_notifies[idx].InUse ||
      g_ras_entry_notifies[idx].Handle != reg) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_INVALID_HANDLE;
  }

  g_ras_entry_notifies[idx].InUse = FALSE;
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI RasShowToastNotificationEx(
  LPCWSTR entry,
  LPCWSTR message,
  DWORD toast_type,
  DWORD flags,
  PVOID extra
)
{
  (void)flags;
  (void)extra;
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_TOAST_SLOT *slot = nullptr;
  for (DWORD i = 0; i < RAS_MAX_TOASTS; i++) {
    if (g_ras_toasts[i].InUse &&
        _wcsicmp(g_ras_toasts[i].EntryName, entry) == 0) {
      slot = &g_ras_toasts[i];
      break;
    }
  }

  if (!slot) {
    for (DWORD i = 0; i < RAS_MAX_TOASTS; i++) {
      if (!g_ras_toasts[i].InUse) {
        slot = &g_ras_toasts[i];
        memset(slot, 0, sizeof(*slot));
        slot->InUse = TRUE;
        lstrcpynW(slot->EntryName, entry, 257);
        break;
      }
    }
  }

  if (slot) {
    slot->Type = toast_type;
    if (message) {
      lstrcpynW(slot->Message, message, 257);
    }
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return slot ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
}

DWORD WINAPI RasRemoveToastNotification(LPCWSTR entry)
{
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  for (DWORD i = 0; i < RAS_MAX_TOASTS; i++) {
    if (g_ras_toasts[i].InUse &&
        _wcsicmp(g_ras_toasts[i].EntryName, entry) == 0) {
      g_ras_toasts[i].InUse = FALSE;
      break;
    }
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

static volatile LONG g_ras_dial_cleanup_seq;
static volatile LONG g_ras_cred_isolation;
static volatile LONG g_ras_mobile_mode;
static volatile LONG g_ras_nqm_events;

DWORD WINAPI RasCompleteDialMachineCleanup(void)
{
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  InterlockedIncrement(&g_ras_dial_cleanup_seq);
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI DwRasUninitialize(void)
{
  cleanup_all_state();
  return ERROR_SUCCESS;
}

DWORD WINAPI UnInitializeRAS(void)
{
  cleanup_all_state();
  return ERROR_SUCCESS;
}

BOOL WINAPI IsCredentialIsolationEnabled(void)
{
  RtlAcquireSRWLockShared(&g_ras_lock);
  BOOL enabled = g_ras_cred_isolation != 0;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return enabled;
}

DWORD WINAPI RasMobileCore(void)
{
  RtlAcquireSRWLockShared(&g_ras_lock);
  DWORD mode = (DWORD)g_ras_mobile_mode;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return mode;
}

DWORD WINAPI RasNQMStateEnteredNotification(void)
{
  RtlAcquireSRWLockExclusive(&g_ras_lock);
  InterlockedIncrement(&g_ras_nqm_events);
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

BOOL __cdecl RasParserSetThreadHandle(HANDLE thread_handle)
{
  if (g_parser_tls == TLS_OUT_OF_INDEXES) {
    return FALSE;
  }

  return TlsSetValue(g_parser_tls, thread_handle) ? TRUE : FALSE;
}

BOOL WINAPI ValidateEntryName(LPCWSTR name)
{
  return is_valid_entry_name_w(name);
}

DWORD WINAPI ComputeHashFromEntryName(LPCWSTR name, LPDWORD out_hash)
{
  if (!name || !out_hash) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_hash = hash_wstr_ci(name);
  return ERROR_SUCCESS;
}

BOOL WINAPI GetPhonebookDirectory(DWORD mode, LPWSTR out_dir, DWORD cch)
{
  return get_pbk_dir_impl(mode, out_dir, cch);
}

BOOL WINAPI GetPublicPhonebookPath(LPWSTR out_path, DWORD cch)
{
  return get_default_pbk_path(out_path, cch);
}

BOOL WINAPI GetPersonalPhonebookPath(
  LPCWSTR file_name,
  LPWSTR out_path,
  DWORD cch
)
{
  if (!out_path || cch == 0u) {
    return FALSE;
  }

  WCHAR dir[MAX_PATH];
  if (!get_pbk_dir_impl(1u, dir, MAX_PATH)) {
    return FALSE;
  }

  LPCWSTR fname = (file_name && *file_name) ? file_name : L"rasphone.pbk";
  SIZE_T dlen = wcslen(dir);
  SIZE_T flen = wcslen(fname);
  if (dlen + flen + 1u > cch) {
    return FALSE;
  }

  memcpy(out_path, dir, dlen * sizeof(WCHAR));
  memcpy(out_path + dlen, fname, (flen + 1u) * sizeof(WCHAR));
  return TRUE;
}

BOOL WINAPI IsPublicPhonebook(LPCWSTR path)
{
  if (!path || !*path) {
    return TRUE;
  }

  WCHAR pub[MAX_PATH];
  if (!get_default_pbk_path(pub, MAX_PATH)) {
    return FALSE;
  }

  return _wcsicmp(path, pub) == 0;
}

BOOL WINAPI RasIsPublicPhonebook(LPCWSTR path)
{
  return IsPublicPhonebook(path);
}

BOOL WINAPI IsRouterPhonebook(LPCWSTR path)
{
  if (!path || !*path) {
    return FALSE;
  }

  WCHAR dir[MAX_PATH];
  if (!get_pbk_dir_impl(2u, dir, MAX_PATH)) {
    return FALSE;
  }

  WCHAR rtr[MAX_PATH];
  _snwprintf(rtr, MAX_PATH, L"%srouter.pbk", dir);
  return _wcsicmp(path, rtr) == 0;
}

DWORD WINAPI RasGetPbkPath(
  LPCWSTR phonebook,
  LPCWSTR entry,
  DWORD flags,
  LPWSTR out_path
)
{
  (void)entry;
  (void)flags;
  if (!out_path) {
    return ERROR_INVALID_PARAMETER;
  }

  resolve_pbk_path(phonebook, out_path);
  return out_path[0] ? ERROR_SUCCESS : RAS_ERR_CANNOT_OPEN_PHONEBOOK;
}

DWORD WINAPI GetPbkAndEntryName(
  LPCWSTR phonebook,
  LPCWSTR entry,
  DWORD flags,
  LPWSTR out_pbk,
  LPWSTR out_entry
)
{
  (void)flags;
  if (!out_pbk || !out_entry) {
    return ERROR_INVALID_PARAMETER;
  }

  resolve_pbk_path(phonebook, out_pbk);
  if (entry && *entry) {
    lstrcpynW(out_entry, entry, 257);
  }
  else {
    out_entry[0] = 0;
  }
  return ERROR_SUCCESS;
}

DWORD WINAPI RasWriteSharedPbkOptions(
  LPCWSTR phonebook,
  LPCWSTR entry,
  DWORD options,
  DWORD flags
)
{
  (void)flags;
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  e->Options = options;
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI PbdevicetypeFromPszType(LPCWSTR type)
{
  if (!type || !*type) {
    return PBDT_None;
  }

  if (_wcsicmp(type, L"modem") == 0) {
    return PBDT_Modem;
  }
  else if (_wcsicmp(type, L"isdn") == 0) {
    return PBDT_Isdn;
  }
  else if (_wcsicmp(type, L"x25") == 0) {
    return PBDT_X25;
  }
  else if (_wcsicmp(type, L"pad") == 0) {
    return PBDT_Pad;
  }
  else if (_wcsicmp(type, L"switch") == 0) {
    return PBDT_Switch;
  }
  else if (_wcsicmp(type, L"serial") == 0) {
    return PBDT_Serial;
  }
  else if (_wcsicmp(type, L"parallel") == 0) {
    return PBDT_Parallel;
  }
  else if (_wcsicmp(type, L"pptp") == 0) {
    return PBDT_Pptp;
  }
  else if (_wcsicmp(type, L"atm") == 0) {
    return PBDT_Atm;
  }
  else if (_wcsicmp(type, L"l2tp") == 0) {
    return PBDT_L2tp;
  }
  else if (_wcsicmp(type, L"irda") == 0) {
    return PBDT_Irda;
  }
  else if (_wcsicmp(type, L"pppoe") == 0 || _wcsicmp(type, L"broadband") == 0) {
    return PBDT_Pppoe;
  }
  else if (_wcsicmp(type, L"sstp") == 0) {
    return PBDT_Sstp;
  }
  else if (_wcsicmp(type, L"ikev2") == 0) {
    return PBDT_Ikev2;
  }
  else if (_wcsicmp(type, L"vpn") == 0) {
    return PBDT_Vpn;
  }

  return PBDT_Other;
}

DWORD WINAPI RdtFromPbdt(DWORD pbdt, DWORD vpn_strategy)
{
  switch (pbdt) {
    case PBDT_Modem:
      return RDT_Modem;
    case PBDT_Isdn:
      return RDT_Isdn;
    case PBDT_X25:
    case PBDT_Pad:
      return RDT_X25;
    case PBDT_Serial:
      return RDT_Serial;
    case PBDT_Parallel:
      return RDT_Parallel;
    case PBDT_Atm:
      return RDT_Atm;
    case PBDT_Irda:
      return RDT_Irda;
    case PBDT_Pppoe:
      return RDT_PPPoE;
    case PBDT_Pptp:
      return RDT_Tunnel_Pptp;
    case PBDT_L2tp:
      return RDT_Tunnel_L2tp;
    case PBDT_Sstp:
      return RDT_Tunnel_Sstp;
    case PBDT_Ikev2:
      return RDT_Tunnel_Ikev2;
    case PBDT_Vpn:
      if (vpn_strategy == 2u) {
        return RDT_Tunnel_Pptp;
      }
      else if (vpn_strategy == 4u) {
        return RDT_Tunnel_L2tp;
      }
      else if (vpn_strategy == 6u) {
        return RDT_Tunnel_Sstp;
      }
      return RDT_Tunnel_Ikev2;
    default:
      return RDT_Direct;
  }
}

BOOL WINAPI IsValidPbportForVPNStrategy(PVOID port_ptr, DWORD vpn_strategy)
{
  PBK_PORT_NODE *port = port_ptr;
  if (!port) {
    return FALSE;
  }

  DWORD pbdt = port->Pbdt;
  if (pbdt == PBDT_Vpn || pbdt == PBDT_Pptp || pbdt == PBDT_L2tp ||
      pbdt == PBDT_Sstp || pbdt == PBDT_Ikev2) {
    if (vpn_strategy == 0u) {
      return TRUE;
    }
    if (vpn_strategy == 2u && pbdt == PBDT_Pptp) {
      return TRUE;
    }
    if (vpn_strategy == 4u && pbdt == PBDT_L2tp) {
      return TRUE;
    }
    if (vpn_strategy == 6u && pbdt == PBDT_Sstp) {
      return TRUE;
    }
    if (vpn_strategy == 8u && pbdt == PBDT_Ikev2) {
      return TRUE;
    }
    return TRUE;
  }

  return FALSE;
}

DWORD WINAPI CopyToPbport(PVOID dst_ptr, PVOID src_ptr)
{
  PBK_PORT_NODE *dst = dst_ptr;
  const PBK_PORT_NODE *src = src_ptr;
  if (!dst || !src) {
    return ERROR_INVALID_PARAMETER;
  }

  *dst = *src;
  dst->Next = nullptr;
  return ERROR_SUCCESS;
}

PVOID WINAPI CreatePhoneNode(void)
{
  PBK_PHONE_NODE *node = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*node)
  );
  if (!node) {
    return nullptr;
  }

  node->Magic = PBK_MAGIC_PHONE;
  node->CountryId = 1u;
  node->CountryCode = 1u;
  return node;
}

void WINAPI DestroyPhoneNode(PVOID node_ptr)
{
  if (node_ptr) {
    HeapFree(GetProcessHeap(), 0, node_ptr);
  }
}

PVOID WINAPI DuplicatePhoneNode(PVOID node_ptr)
{
  const PBK_PHONE_NODE *src = node_ptr;
  if (!src) {
    return nullptr;
  }

  PBK_PHONE_NODE *copy = CreatePhoneNode();
  if (!copy) {
    return nullptr;
  }

  *copy = *src;
  copy->Next = nullptr;
  return copy;
}

PVOID WINAPI CreatePortNode(void)
{
  PBK_PORT_NODE *node = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*node)
  );
  if (!node) {
    return nullptr;
  }

  node->Magic = PBK_MAGIC_PORT;
  lstrcpynW(node->DeviceType, L"vpn", 17);
  lstrcpynW(node->DeviceName, L"WAN Miniport (IKEv2)", 129);
  node->Pbdt = PBDT_Ikev2;
  return node;
}

void WINAPI DestroyPortNode(PVOID node_ptr)
{
  if (node_ptr) {
    HeapFree(GetProcessHeap(), 0, node_ptr);
  }
}

PVOID WINAPI CreateLinkNode(void)
{
  PBK_LINK_NODE *node = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*node)
  );
  if (!node) {
    return nullptr;
  }

  node->Magic = PBK_MAGIC_LINK;
  node->Port.Magic = PBK_MAGIC_PORT;
  lstrcpynW(node->Port.DeviceType, L"vpn", 17);
  lstrcpynW(node->Port.DeviceName, L"WAN Miniport (IKEv2)", 129);
  node->Port.Pbdt = PBDT_Ikev2;
  node->Bps = 100000000u;
  node->Enabled = TRUE;
  return node;
}

void WINAPI DestroyLinkNode(PVOID node_ptr)
{
  PBK_LINK_NODE *link = node_ptr;
  if (!link) {
    return;
  }

  PBK_PHONE_NODE *ph = link->Phones;
  while (ph) {
    PBK_PHONE_NODE *next = ph->Next;
    DestroyPhoneNode(ph);
    ph = next;
  }

  HeapFree(GetProcessHeap(), 0, link);
}

PVOID WINAPI CreateEntryNode(BOOL allocate_link)
{
  PBK_ENTRY_NODE *node = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*node)
  );
  if (!node) {
    return nullptr;
  }

  node->Magic = PBK_MAGIC_ENTRY;
  node->EntryType = 2u;
  node->FramingProtocol = 1u;
  node->NetProtocols = 4u;
  if (allocate_link) {
    node->Links = CreateLinkNode();
  }
  return node;
}

void WINAPI DestroyEntryNode(PVOID node_ptr)
{
  PBK_ENTRY_NODE *ent = node_ptr;
  if (!ent) {
    return;
  }

  PBK_LINK_NODE *ln = ent->Links;
  while (ln) {
    PBK_LINK_NODE *next = ln->Next;
    DestroyLinkNode(ln);
    ln = next;
  }

  HeapFree(GetProcessHeap(), 0, ent);
}

PVOID WINAPI DuplicateEntryNode(PVOID node_ptr)
{
  const PBK_ENTRY_NODE *src = node_ptr;
  if (!src) {
    return nullptr;
  }

  PBK_ENTRY_NODE *copy = CreateEntryNode(FALSE);
  if (!copy) {
    return nullptr;
  }

  *copy = *src;
  copy->Next = nullptr;
  copy->Links = nullptr;

  PBK_LINK_NODE **tail = &copy->Links;
  for (const PBK_LINK_NODE *ln = src->Links; ln; ln = ln->Next) {
    PBK_LINK_NODE *lcopy = CreateLinkNode();
    if (!lcopy) {
      DestroyEntryNode(copy);
      return nullptr;
    }

    *lcopy = *ln;
    lcopy->Next = nullptr;
    lcopy->Phones = nullptr;

    PBK_PHONE_NODE **ptail = &lcopy->Phones;
    for (const PBK_PHONE_NODE *ph = ln->Phones; ph; ph = ph->Next) {
      PBK_PHONE_NODE *pcopy = DuplicatePhoneNode((PVOID)ph);
      if (!pcopy) {
        DestroyLinkNode(lcopy);
        DestroyEntryNode(copy);
        return nullptr;
      }
      *ptail = pcopy;
      ptail = &pcopy->Next;
    }

    *tail = lcopy;
    tail = &lcopy->Next;
  }

  return copy;
}

PVOID WINAPI EntryNodeFromName(PVOID list_head, LPCWSTR name)
{
  if (!list_head || !name || !*name) {
    return nullptr;
  }

  PBK_ENTRY_NODE *cur = list_head;
  if (cur->Magic == PBK_MAGIC_FILE) {
    cur = ((PBK_FILE *)list_head)->Entries;
  }

  while (cur) {
    if (_wcsicmp(cur->EntryName, name) == 0) {
      return cur;
    }
    cur = cur->Next;
  }

  return nullptr;
}

PVOID WINAPI GetFirstPhoneNode(PVOID link_ptr)
{
  PBK_LINK_NODE *link = link_ptr;
  if (!link) {
    return nullptr;
  }

  if (link->Magic == PBK_MAGIC_ENTRY) {
    PBK_ENTRY_NODE *ent = link_ptr;
    link = ent->Links;
  }

  if (!link) {
    return nullptr;
  }

  if (!link->Phones) {
    link->Phones = CreatePhoneNode();
  }
  return link->Phones;
}

DWORD WINAPI ChangeEntryType(PVOID entry_node, DWORD new_type)
{
  PBK_ENTRY_NODE *ent = entry_node;
  if (!ent) {
    return ERROR_INVALID_PARAMETER;
  }

  ent->EntryType = new_type;
  return ERROR_SUCCESS;
}

DWORD WINAPI SetDefaultModemSettings(PVOID link_ptr)
{
  PBK_LINK_NODE *link = link_ptr;
  if (!link) {
    return ERROR_INVALID_PARAMETER;
  }

  link->Bps = 115200u;
  link->Enabled = TRUE;
  return ERROR_SUCCESS;
}

DWORD WINAPI LoadPortsList2(HANDLE token, PVOID *out_list, BOOL include_all)
{
  (void)token;
  (void)include_all;
  if (!out_list) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_list = nullptr;
  PBK_PORT_NODE *head = nullptr;
  PBK_PORT_NODE **tail = &head;
  SIZE_T n = sizeof(g_ras_devices) / sizeof(g_ras_devices[0]);
  for (SIZE_T i = 0; i < n; i++) {
    PBK_PORT_NODE *node = CreatePortNode();
    if (!node) {
      while (head) {
        PBK_PORT_NODE *next = head->Next;
        DestroyPortNode(head);
        head = next;
      }
      return ERROR_NOT_ENOUGH_MEMORY;
    }

    _snwprintf(node->PortName, 17, L"VPN%u-0", (DWORD)i);
    lstrcpynW(node->DeviceType, g_ras_devices[i].Type, 17);
    lstrcpynW(node->DeviceName, g_ras_devices[i].Name, 129);
    node->Pbdt = g_ras_devices[i].Pbdt;
    *tail = node;
    tail = &node->Next;
  }

  *out_list = head;
  return ERROR_SUCCESS;
}

DWORD WINAPI ReadPhonebookFile(
  LPCWSTR path,
  PVOID user_ctx,
  LPCWSTR entry_filter,
  DWORD flags,
  PVOID *out_pbk
)
{
  (void)user_ctx;
  if (!out_pbk) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_pbk = nullptr;
  PBK_FILE *pbk = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*pbk));
  if (!pbk) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  pbk->Magic = PBK_MAGIC_FILE;
  pbk->Flags = flags;
  resolve_pbk_path(path, pbk->Path);

  WCHAR names[64][257];
  DWORD total = collect_all_entry_names(path, names, 64u);
  PBK_ENTRY_NODE **tail = &pbk->Entries;
  for (DWORD i = 0; i < total; i++) {
    if (entry_filter && *entry_filter &&
        _wcsicmp(names[i], entry_filter) != 0) {
      continue;
    }

    PBK_ENTRY_NODE *node = CreateEntryNode(TRUE);
    if (!node) {
      break;
    }

    lstrcpynW(node->EntryName, names[i], 257);
    *tail = node;
    tail = &node->Next;
    pbk->EntryCount++;
  }

  *out_pbk = pbk;
  return ERROR_SUCCESS;
}

DWORD WINAPI WritePhonebookFile(PVOID pbk_ptr, LPCWSTR entry_to_delete)
{
  PBK_FILE *pbk = pbk_ptr;
  if (!pbk || pbk->Magic != PBK_MAGIC_FILE) {
    return ERROR_INVALID_PARAMETER;
  }

  if (entry_to_delete && *entry_to_delete) {
    RasDeleteEntryW(pbk->Path, entry_to_delete);
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  for (PBK_ENTRY_NODE *cur = pbk->Entries; cur; cur = cur->Next) {
    if (!cur->EntryName[0]) {
      continue;
    }

    RAS_PBK_ENTRY *e = alloc_entry_locked(pbk->Path, cur->EntryName);
    if (e) {
      e->Type = cur->EntryType;
      e->VpnStrategy = cur->VpnStrategy;
      e->NetProtocols = cur->NetProtocols;
      e->FramingProtocol = cur->FramingProtocol;
      e->Options = cur->Options;
    }
  }
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

void WINAPI ClosePhonebookFile(PVOID pbk_ptr)
{
  PBK_FILE *pbk = pbk_ptr;
  if (!pbk || pbk->Magic != PBK_MAGIC_FILE) {
    return;
  }

  PBK_ENTRY_NODE *cur = pbk->Entries;
  while (cur) {
    PBK_ENTRY_NODE *next = cur->Next;
    DestroyEntryNode(cur);
    cur = next;
  }

  HeapFree(GetProcessHeap(), 0, pbk);
}

DWORD WINAPI GetCountryCodeAndID(PVOID entry_ptr)
{
  if (!entry_ptr) {
    return ERROR_INVALID_PARAMETER;
  }

  RASENTRYW_LOCAL *re = entry_ptr;
  if (re->dwSize >= sizeof(DWORD) * 4u) {
    re->dwCountryID = 1u;
    re->dwCountryCode = 1u;
  }
  return ERROR_SUCCESS;
}

DWORD WINAPI GetOverridableParam(
  LPCWSTR phonebook,
  LPCWSTR entry,
  LPDWORD out_param
)
{
  if (!out_param) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_param = 0u;
  if (!entry || !*entry) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  *out_param = e->Options;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI GetPreferredDestinationForEntry(
  LPCWSTR phonebook,
  LPCWSTR entry,
  LPWSTR *out_dest
)
{
  if (!entry || !*entry || !out_dest) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_dest = nullptr;
  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  LPCWSTR src = e->PreferredDest[0] ? e->PreferredDest : e->PhoneNumber;
  SIZE_T bytes = (wcslen(src) + 1u) * sizeof(WCHAR);
  LPWSTR copy = HeapAlloc(GetProcessHeap(), 0, bytes);
  if (!copy) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  memcpy(copy, src, bytes);
  *out_dest = copy;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI UpdatePreferredVPNDestinationInRegistry(
  LPCWSTR phonebook,
  LPCWSTR entry,
  LPCWSTR dest
)
{
  if (!entry || !*entry || !dest) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  lstrcpynW(e->PreferredDest, dest, 257);
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI EnableOrDisableNetComponent(
  PVOID entry_ptr,
  LPCWSTR component_id,
  BOOL enable
)
{
  if (!entry_ptr || !component_id) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD bit = 1u << (hash_wstr_ci(component_id) & 31u);
  PBK_ENTRY_NODE *ent = entry_ptr;
  if (ent->Magic == PBK_MAGIC_ENTRY) {
    if (enable) {
      ent->Options |= bit;
    }
    else {
      ent->Options &= ~bit;
    }
    return ERROR_SUCCESS;
  }

  return ERROR_SUCCESS;
}

BOOL WINAPI FIsNetComponentListed(
  PVOID entry_ptr,
  LPCWSTR component_id,
  LPBOOL out_listed,
  LPDWORD out_flags
)
{
  if (out_listed) {
    *out_listed = FALSE;
  }
  if (out_flags) {
    *out_flags = 0u;
  }
  if (!entry_ptr || !component_id) {
    return FALSE;
  }

  DWORD bit = 1u << (hash_wstr_ci(component_id) & 31u);
  PBK_ENTRY_NODE *ent = entry_ptr;
  if (ent->Magic == PBK_MAGIC_ENTRY) {
    BOOL set = (ent->Options & bit) != 0u;
    if (out_listed) {
      *out_listed = set;
    }
    return set;
  }

  return FALSE;
}

BOOL WINAPI DoesProtocolListInfoContain(PVOID list_ptr, DWORD protocol)
{
  if (!list_ptr) {
    return FALSE;
  }

  const DWORD *arr = list_ptr;
  DWORD count = arr[0];
  if (count > 64u) {
    count = 64u;
  }

  for (DWORD i = 0; i < count; i++) {
    if (arr[1u + i] == protocol) {
      return TRUE;
    }
  }

  return FALSE;
}

DWORD WINAPI IsProtocolListInfoEmpty(PVOID list_ptr, LPBOOL is_empty)
{
  if (!list_ptr || !is_empty) {
    return ERROR_INVALID_PARAMETER;
  }

  const DWORD *arr = list_ptr;
  *is_empty = (arr[0] == 0u) ? TRUE : FALSE;
  return ERROR_SUCCESS;
}

DWORD WINAPI IsProtocolListInfoValid(PVOID list_ptr)
{
  if (!list_ptr) {
    return ERROR_INVALID_PARAMETER;
  }

  const DWORD *arr = list_ptr;
  if (arr[0] > 64u) {
    return ERROR_INVALID_PARAMETER;
  }

  return ERROR_SUCCESS;
}

DWORD WINAPI DwCloneEntry(
  LPCWSTR phonebook,
  LPCWSTR src_entry,
  LPCWSTR dst_entry
)
{
  if (!src_entry || !*src_entry || !is_valid_entry_name_w(dst_entry)) {
    return ERROR_INVALID_NAME;
  }

  RtlAcquireSRWLockExclusive(&g_ras_lock);
  RAS_PBK_ENTRY *src = find_entry_locked(phonebook, src_entry);
  if (!src) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  if (find_entry_locked(phonebook, dst_entry)) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return ERROR_ALREADY_EXISTS;
  }

  RAS_PBK_ENTRY *dst = alloc_entry_locked(phonebook, dst_entry);
  if (!dst) {
    RtlReleaseSRWLockExclusive(&g_ras_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  WCHAR saved_pbk[MAX_PATH];
  lstrcpynW(saved_pbk, dst->Phonebook, MAX_PATH);
  GUID saved_guid = dst->Guid;
  *dst = *src;
  dst->DeviceConfig = nullptr;
  dst->DeviceConfigSize = 0u;
  dst->CustomAuthData = nullptr;
  dst->CustomAuthSize = 0u;
  dst->EapUserData = nullptr;
  dst->EapUserDataSize = 0u;
  dst->AdvancedProps = nullptr;
  dst->AdvancedPropsSize = 0u;
  for (DWORD i = 0; i < RAS_MAX_SUBENTRIES; i++) {
    dst->SubEntries[i].DeviceConfig = nullptr;
    dst->SubEntries[i].DeviceConfigSize = 0u;
  }
  lstrcpynW(dst->Phonebook, saved_pbk, MAX_PATH);
  lstrcpynW(dst->EntryName, dst_entry, 257);
  dst->NameHash = hash_wstr_ci(dst_entry);
  dst->Guid = saved_guid;
  RtlReleaseSRWLockExclusive(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI DwEnumEntryDetailsEx(
  LPCWSTR phonebook,
  PVOID details_buf,
  LPDWORD bytes,
  LPDWORD count,
  DWORD flags
)
{
  (void)flags;
  return RasEnumEntriesW(nullptr, phonebook, details_buf, bytes, count);
}

DWORD WINAPI DwEnumEntryDetails(
  LPCWSTR phonebook,
  PVOID details_buf,
  LPDWORD bytes,
  LPDWORD count
)
{
  return DwEnumEntryDetailsEx(phonebook, details_buf, bytes, count, 0u);
}

DWORD WINAPI DwGetCustomAuthData(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PBYTE *out_buf
)
{
  if (!entry || !*entry || !out_buf) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_buf = nullptr;
  DWORD sz = 0u;
  DWORD rc = RasGetCustomAuthDataW(phonebook, entry, nullptr, &sz);
  if (rc == ERROR_SUCCESS && sz == 0u) {
    return ERROR_SUCCESS;
  }

  if (rc != RAS_ERR_BUFFER_TOO_SMALL) {
    return rc;
  }

  BYTE *buf = HeapAlloc(GetProcessHeap(), 0, sz);
  if (!buf) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  rc = RasGetCustomAuthDataW(phonebook, entry, buf, &sz);
  if (rc != ERROR_SUCCESS) {
    HeapFree(GetProcessHeap(), 0, buf);
    return rc;
  }

  *out_buf = buf;
  return ERROR_SUCCESS;
}

DWORD WINAPI DwSetCustomAuthData(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PBYTE data
)
{
  return RasSetCustomAuthDataW(phonebook, entry, data, data ? 1u : 0u);
}

DWORD WINAPI DwGetCustomDllEntryPoint(
  LPCWSTR dll_name,
  BOOL dial_func,
  DWORD flags,
  PVOID *out_proc,
  HMODULE *out_mod,
  LPCWSTR reserved1,
  DWORD reserved2
)
{
  (void)dial_func;
  (void)flags;
  (void)reserved1;
  (void)reserved2;
  if (!dll_name || !*dll_name || !out_proc) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_proc = nullptr;
  if (out_mod) {
    *out_mod = nullptr;
  }
  return ERROR_NOT_FOUND;
}

DWORD WINAPI DwGetEntryMode(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID pbk_file,
  LPDWORD out_mode
)
{
  (void)pbk_file;
  if (!entry || !*entry || !out_mode) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  *out_mode = e->EntryMode;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI DDMComputeLuid(PVOID luid_ptr)
{
  if (!luid_ptr) {
    return ERROR_INVALID_PARAMETER;
  }

  ULONGLONG *luid = luid_ptr;
  if (*luid == 0u) {
    *luid = ((ULONGLONG)23u << 48) | 1u;
  }
  return ERROR_SUCCESS;
}

void WINAPI DDMFreeDialingParam(PVOID param)
{
  if (param) {
    HeapFree(GetProcessHeap(), 0, param);
  }
}

void WINAPI DDMFreePhonebookContext(PVOID ctx)
{
  if (ctx) {
    HeapFree(GetProcessHeap(), 0, ctx);
  }
}

void WINAPI DDMFreeRemoteEndpoint(PVOID endpoints, DWORD count)
{
  (void)count;
  if (endpoints) {
    HeapFree(GetProcessHeap(), 0, endpoints);
  }
}

DWORD WINAPI DDMGetPhoneBookContext(
  LPCWSTR phonebook,
  LPCWSTR entry,
  PVOID *out_ctx
)
{
  if (!entry || !*entry || !out_ctx) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_ctx = nullptr;
  RtlAcquireSRWLockShared(&g_ras_lock);
  RAS_PBK_ENTRY *e = find_entry_locked(phonebook, entry);
  if (!e) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return RAS_ERR_CANNOT_FIND_PHONEBOOK_ENTRY;
  }

  DDM_PBK_CTX *ctx = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ctx)
  );
  if (!ctx) {
    RtlReleaseSRWLockShared(&g_ras_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  ctx->Magic = DDM_MAGIC_CTX;
  lstrcpynW(ctx->Phonebook, e->Phonebook, MAX_PATH);
  lstrcpynW(ctx->EntryName, e->EntryName, 257);
  ctx->Luid = ((ULONGLONG)23u << 48) | (ULONGLONG)e->NameHash;
  ctx->VpnStrategy = e->VpnStrategy;
  ctx->Type = e->Type;
  lstrcpynW(
    ctx->Destination,
    e->PreferredDest[0] ? e->PreferredDest : e->PhoneNumber,
    257
  );
  *out_ctx = ctx;
  RtlReleaseSRWLockShared(&g_ras_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI DDMGetAddressesFromPhonebook(
  PVOID ctx_ptr,
  PVOID *out_addrs,
  LPDWORD out_count,
  DWORD flags
)
{
  (void)flags;
  DDM_PBK_CTX *ctx = ctx_ptr;
  if (!ctx || ctx->Magic != DDM_MAGIC_CTX || !out_addrs || !out_count) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_addrs = nullptr;
  *out_count = 0u;
  if (!ctx->Destination[0]) {
    return ERROR_SUCCESS;
  }

  SIZE_T bytes = (wcslen(ctx->Destination) + 1u) * sizeof(WCHAR);
  LPWSTR copy = HeapAlloc(GetProcessHeap(), 0, bytes);
  if (!copy) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  memcpy(copy, ctx->Destination, bytes);
  *out_addrs = copy;
  *out_count = 1u;
  return ERROR_SUCCESS;
}

DWORD WINAPI DDMGetTunnelEndpoints(
  PVOID ctx_ptr,
  PVOID *out_endpoints,
  LPDWORD out_count,
  DWORD flags
)
{
  return DDMGetAddressesFromPhonebook(ctx_ptr, out_endpoints, out_count, flags);
}

DWORD WINAPI DDMGetEapInfo(
  PVOID ctx_ptr,
  HANDLE token,
  PBYTE *out_data,
  LPDWORD out_size,
  DWORD flags
)
{
  (void)flags;
  DDM_PBK_CTX *ctx = ctx_ptr;
  if (!ctx || ctx->Magic != DDM_MAGIC_CTX || !out_data || !out_size) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_data = nullptr;
  *out_size = 0u;
  DWORD sz = 0u;
  DWORD rc = RasGetEapUserDataW(
    token, ctx->Phonebook, ctx->EntryName, nullptr, &sz
  );
  if (rc == ERROR_SUCCESS && sz == 0u) {
    return ERROR_SUCCESS;
  }

  if (rc != RAS_ERR_BUFFER_TOO_SMALL) {
    return rc;
  }

  BYTE *buf = HeapAlloc(GetProcessHeap(), 0, sz);
  if (!buf) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  rc = RasGetEapUserDataW(token, ctx->Phonebook, ctx->EntryName, buf, &sz);
  if (rc != ERROR_SUCCESS) {
    HeapFree(GetProcessHeap(), 0, buf);
    return rc;
  }

  *out_data = buf;
  *out_size = sz;
  return ERROR_SUCCESS;
}

DWORD WINAPI DDMGetEapUserIdentityW(
  LPCWSTR phonebook,
  LPCWSTR entry,
  DWORD flags,
  HWND hwnd,
  PVOID *out_identity
)
{
  return RasGetEapUserIdentityW(phonebook, entry, flags, hwnd, out_identity);
}

DWORD WINAPI DDMGetPhonebookInfo(
  PVOID ctx_ptr,
  PVOID a2,
  PVOID a3,
  PVOID a4,
  PVOID a5,
  PVOID a6,
  PVOID a7,
  PVOID a8,
  PVOID a9,
  PVOID a10,
  PVOID a11,
  PVOID a12,
  PVOID a13,
  PVOID a14,
  PVOID a15,
  PVOID a16,
  PVOID a17,
  PVOID a18,
  PVOID a19,
  PVOID a20,
  PVOID a21
)
{
  (void)a2;
  (void)a3;
  (void)a4;
  (void)a5;
  (void)a6;
  (void)a7;
  (void)a8;
  (void)a9;
  (void)a10;
  (void)a11;
  (void)a12;
  (void)a13;
  (void)a14;
  (void)a15;
  (void)a16;
  (void)a17;
  (void)a18;
  (void)a19;
  (void)a20;
  (void)a21;
  DDM_PBK_CTX *ctx = ctx_ptr;
  if (!ctx || ctx->Magic != DDM_MAGIC_CTX) {
    return ERROR_INVALID_PARAMETER;
  }

  return ERROR_SUCCESS;
}

DWORD WINAPI DDMGetProtocolStartParams(
  PVOID ctx_ptr,
  DWORD protocol,
  PVOID a3,
  PVOID a4,
  PVOID a5,
  PVOID a6,
  PVOID a7,
  PVOID a8
)
{
  (void)protocol;
  (void)a3;
  (void)a4;
  (void)a5;
  (void)a6;
  (void)a7;
  (void)a8;
  DDM_PBK_CTX *ctx = ctx_ptr;
  if (!ctx || ctx->Magic != DDM_MAGIC_CTX) {
    return ERROR_INVALID_PARAMETER;
  }

  return ERROR_SUCCESS;
}

DWORD WINAPI DDMGetRasDialParams(PVOID out_params)
{
  if (!out_params) {
    return ERROR_INVALID_PARAMETER;
  }

  RASDIALPARAMSW_LOCAL *dp = out_params;
  if (dp->dwSize < sizeof(RASDIALPARAMSW_LOCAL)) {
    return RAS_ERR_INVALID_SIZE;
  }

  BOOL has_pw = FALSE;
  return RasGetEntryDialParamsW(nullptr, dp, &has_pw);
}

DWORD WINAPI DDMGetRasDialingParams(
  PVOID ctx_ptr,
  PVOID a2,
  PVOID a3,
  PVOID a4,
  PVOID a5,
  PVOID a6,
  PVOID a7,
  PVOID a8,
  PVOID a9,
  PVOID a10
)
{
  (void)a2;
  (void)a3;
  (void)a4;
  (void)a5;
  (void)a6;
  (void)a7;
  (void)a8;
  (void)a9;
  (void)a10;
  DDM_PBK_CTX *ctx = ctx_ptr;
  if (!ctx || ctx->Magic != DDM_MAGIC_CTX) {
    return ERROR_INVALID_PARAMETER;
  }

  return ERROR_SUCCESS;
}

DWORD WINAPI DDMRasPbkEntryCleanup(PVOID entry_ptr)
{
  if (!entry_ptr) {
    return ERROR_INVALID_PARAMETER;
  }

  PBK_ENTRY_NODE *ent = entry_ptr;
  if (ent->Magic == PBK_MAGIC_ENTRY) {
    DestroyEntryNode(ent);
  }
  return ERROR_SUCCESS;
}

DWORD WINAPI DDMUpdateProtocolConfigInfoFromEntry(
  PVOID ctx_ptr,
  DWORD protocol,
  PVOID config_info
)
{
  (void)protocol;
  DDM_PBK_CTX *ctx = ctx_ptr;
  if (!ctx || ctx->Magic != DDM_MAGIC_CTX || !config_info) {
    return ERROR_INVALID_PARAMETER;
  }

  return ERROR_SUCCESS;
}
