/*
 * services.exe, the service control manager.
 *
 * the database is the registry under HKLM\SYSTEM\CurrentControlSet\Services, read at start and kept in records.
 * one lock protects records, handles and images. every wait releases it on the condition variable that any state
 * change wakes.
 */
#ifndef MIME_SERVICES_H
#define MIME_SERVICES_H

#include <mime/scm.h>
#include <mime/ntapi.h>
#include <mime/win32/winsvc.h>
#include <mime/win32/winnls.h>
#include <mime/win32/rpc.h>

/* ------------------------------------------------------------------ advapi32 declarations */

typedef struct _LUID_AND_ATTRIBUTES {
    LUID Luid;
    DWORD Attributes;
} LUID_AND_ATTRIBUTES;

typedef struct _TOKEN_PRIVILEGES {
    DWORD PrivilegeCount;
    LUID_AND_ATTRIBUTES Privileges[1];
} TOKEN_PRIVILEGES;

typedef struct _GENERIC_MAPPING {
    ACCESS_MASK GenericRead, GenericWrite, GenericExecute, GenericAll;
} GENERIC_MAPPING;

typedef struct _PRIVILEGE_SET {
    DWORD PrivilegeCount;
    DWORD Control;
    LUID_AND_ATTRIBUTES Privilege[1];
} PRIVILEGE_SET;

#define SECURITY_MAX_SID_SIZE_ 68
#define SECURITY_DESCRIPTOR_MIN_LENGTH_ 64
#define ERROR_INVALID_SECURITY_DESCR_ 1338L
typedef struct _SECURITY_QUALITY_OF_SERVICE_ {
    DWORD Length;
    DWORD ImpersonationLevel;
    BYTE ContextTrackingMode;
    BYTE EffectiveOnly;
} SECURITY_QUALITY_OF_SERVICE_;
#define TOKEN_ASSIGN_PRIMARY 0x0001
#define TOKEN_DUPLICATE 0x0002
#define TOKEN_IMPERSONATE 0x0004
#define TOKEN_QUERY 0x0008
#define TOKEN_ADJUST_PRIVILEGES 0x0020
#define TOKEN_ADJUST_DEFAULT 0x0080
#define TOKEN_ADJUST_SESSIONID 0x0100
#define TOKEN_ALL_ACCESS 0xF01FF
#define SE_PRIVILEGE_ENABLED 0x2
#define SE_PRIVILEGE_REMOVED 0x4
#define GENERIC_ALL_RIGHT 0x10000000
#define OWNER_SECURITY_INFORMATION 0x1
#define GROUP_SECURITY_INFORMATION 0x2
#define DACL_SECURITY_INFORMATION 0x4
#define SACL_SECURITY_INFORMATION 0x8
#define LABEL_SECURITY_INFORMATION 0x10
#define ATTRIBUTE_SECURITY_INFORMATION_ 0x20
#define SCOPE_SECURITY_INFORMATION_ 0x40
#define PROCESS_TRUST_LABEL_SECURITY_INFORMATION_ 0x80
#define SCM_SECURITY_INFORMATION 0x9Fu
#define SDDL_REVISION_1 1
#define TokenUser 1
#define TokenPrimary 1
#define TokenImpersonation 2
#define TokenSessionId 12

typedef struct _TOKEN_USER_ {
    PSID Sid;
    DWORD Attributes;
} TOKEN_USER_;

WINBASEAPI BOOL WINAPI OpenProcessToken(HANDLE process, DWORD access, PHANDLE token);
WINBASEAPI BOOL WINAPI OpenThreadToken(HANDLE thread, DWORD access, BOOL as_self, PHANDLE token);
WINBASEAPI BOOL WINAPI GetTokenInformation(HANDLE token, DWORD klass, LPVOID info, DWORD length, PDWORD returned);
WINBASEAPI BOOL WINAPI SetTokenInformation(HANDLE token, DWORD klass, LPVOID info, DWORD length);
WINBASEAPI BOOL WINAPI AdjustTokenPrivileges(HANDLE token, BOOL disable_all, TOKEN_PRIVILEGES *state, DWORD length,
                                             TOKEN_PRIVILEGES *previous, PDWORD returned);
WINBASEAPI BOOL WINAPI DuplicateTokenEx(HANDLE token, DWORD access, LPSECURITY_ATTRIBUTES sa, DWORD level, DWORD type,
                                        PHANDLE out);
WINBASEAPI BOOL WINAPI LookupPrivilegeValueW(LPCWSTR system, LPCWSTR name, PLUID luid);
WINBASEAPI BOOL WINAPI ImpersonateNamedPipeClient(HANDLE pipe);
WINBASEAPI BOOL WINAPI RevertToSelf(void);
WINBASEAPI BOOL WINAPI AccessCheck(PSECURITY_DESCRIPTOR sd, HANDLE token, DWORD desired, GENERIC_MAPPING *mapping,
                                   PRIVILEGE_SET *privileges, LPDWORD privileges_length, LPDWORD granted,
                                   LPBOOL status);
WINBASEAPI void WINAPI MapGenericMask(PDWORD mask, GENERIC_MAPPING *mapping);
WINBASEAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR text, DWORD revision,
                                                                            PSECURITY_DESCRIPTOR *sd, PULONG size);
WINBASEAPI DWORD WINAPI GetSecurityDescriptorLength(PSECURITY_DESCRIPTOR sd);
WINBASEAPI BOOL WINAPI IsValidSecurityDescriptor(PSECURITY_DESCRIPTOR sd);
WINBASEAPI BOOL WINAPI GetSecurityDescriptorOwner(PSECURITY_DESCRIPTOR sd, PSID *owner, LPBOOL defaulted);
WINBASEAPI BOOL WINAPI GetSecurityDescriptorGroup(PSECURITY_DESCRIPTOR sd, PSID *group, LPBOOL defaulted);
WINBASEAPI BOOL WINAPI GetSecurityDescriptorDacl(PSECURITY_DESCRIPTOR sd, LPBOOL present, PVOID *dacl, LPBOOL defaulted);
WINBASEAPI BOOL WINAPI GetSecurityDescriptorSacl(PSECURITY_DESCRIPTOR sd, LPBOOL present, PVOID *sacl, LPBOOL defaulted);
WINBASEAPI BOOL WINAPI GetSecurityDescriptorControl(PSECURITY_DESCRIPTOR sd, PWORD control, LPDWORD revision);
WINBASEAPI BOOL WINAPI MakeSelfRelativeSD(PSECURITY_DESCRIPTOR absolute, PSECURITY_DESCRIPTOR relative, LPDWORD length);
WINBASEAPI BOOL WINAPI InitializeSecurityDescriptor(PSECURITY_DESCRIPTOR sd, DWORD revision);
WINBASEAPI BOOL WINAPI SetSecurityDescriptorOwner(PSECURITY_DESCRIPTOR sd, PSID owner, BOOL defaulted);
WINBASEAPI BOOL WINAPI SetSecurityDescriptorGroup(PSECURITY_DESCRIPTOR sd, PSID group, BOOL defaulted);
WINBASEAPI BOOL WINAPI SetSecurityDescriptorDacl(PSECURITY_DESCRIPTOR sd, BOOL present, PVOID dacl, BOOL defaulted);
WINBASEAPI BOOL WINAPI SetSecurityDescriptorSacl(PSECURITY_DESCRIPTOR sd, BOOL present, PVOID sacl, BOOL defaulted);
WINBASEAPI BOOL WINAPI ConvertSidToStringSidW(PSID sid, LPWSTR *text);
WINBASEAPI BOOL WINAPI ConvertStringSidToSidW(LPCWSTR text, PSID *sid);
WINBASEAPI BOOL WINAPI LookupAccountSidW(LPCWSTR system, PSID sid, LPWSTR name, LPDWORD name_size, LPWSTR domain,
                                         LPDWORD domain_size, PDWORD use);
WINBASEAPI BOOL WINAPI LookupAccountNameW(LPCWSTR system, LPCWSTR name, PSID sid, LPDWORD sid_size, LPWSTR domain,
                                          LPDWORD domain_size, PDWORD use);
WINBASEAPI BOOL WINAPI EqualSid(PSID a, PSID b);
WINBASEAPI DWORD WINAPI GetLengthSid(PSID sid);
WINBASEAPI BOOL WINAPI LogonUserW(LPCWSTR user, LPCWSTR domain, LPCWSTR password, DWORD type, DWORD provider,
                                  PHANDLE token);
WINBASEAPI BOOL WINAPI CreateProcessAsUserW(HANDLE token, LPCWSTR application, LPWSTR command_line,
                                            LPSECURITY_ATTRIBUTES process_sa, LPSECURITY_ATTRIBUTES thread_sa,
                                            BOOL inherit, DWORD flags, LPVOID environment, LPCWSTR directory,
                                            LPSTARTUPINFOW startup, LPPROCESS_INFORMATION info);
WINBASEAPI BOOL WINAPI InitiateSystemShutdownExW(LPWSTR machine, LPWSTR message, DWORD timeout, BOOL force,
                                                 BOOL reboot, DWORD reason);
WINBASEAPI BOOL WINAPI SetKernelObjectSecurity(HANDLE handle, DWORD information, PSECURITY_DESCRIPTOR sd);
WINBASEAPI BOOL WINAPI GetKernelObjectSecurity(HANDLE handle, DWORD information, PSECURITY_DESCRIPTOR sd, DWORD length,
                                               LPDWORD needed);
WINBASEAPI BOOL WINAPI AllocateLocallyUniqueId(PLUID luid);
WINBASEAPI BOOL WINAPI GetComputerNameW(LPWSTR name, LPDWORD size);
DWORD AccessServiceSid(const WCHAR *name, BYTE *sid);
WINBASEAPI NTSTATUS NTAPI NtCreateToken(PHANDLE token, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, ULONG type,
                                        PLUID authentication_id, PLARGE_INTEGER expiration, PVOID user, PVOID groups,
                                        PVOID privileges, PVOID owner, PVOID primary_group, PVOID default_dacl,
                                        PVOID source);

/* ------------------------------------------------------------------ records */

#define SVC_NAME_MAX 256
#define MAX_PATH_ 260
#define SVC_MAX_FAILURE_ACTIONS 16

typedef struct SERVICE SERVICE;
typedef struct IMAGE IMAGE;
typedef struct CLIENT CLIENT;
typedef struct NOTIFY NOTIFY;

struct SERVICE {
    SERVICE *Next;
    WCHAR Name[SVC_NAME_MAX + 1];
    WCHAR *DisplayName; /* falls back to Name. */
    WCHAR *Group;       /* or NULL. */
    WCHAR *DepServices; /* DependOnService, a multi sz. */
    WCHAR *DepGroups;   /* DependOnGroup. */
    DWORD Type, Start, ErrorControl, Tag;
    BOOL MarkedForDelete;   /* freed once nothing holds it and it has stopped. */
    BOOL DelayedStart;      /* DelayedAutostart: started after the other automatic services. */
    BOOL FailureOnNonCrash; /* failure actions also run when it stops with an error. */
    BOOL StopRequested;     /* a stopping control was sent. */
    BOOL ShutdownStopping;  /* stopped by the shutdown. */
    BOOL Loaded;
    /* as the service reports it. */
    SERVICE_STATUS Status;
    DWORD ServiceFlags; /* SERVICE_RUNS_IN_SYSTEM_PROCESS and the like. */
    IMAGE *Image;
    UINT64 StatusId; /* the handle the service process reports status with. */
    ULONGLONG StateTick;
    DWORD StartError; /* the result of the last start. */
    DWORD StartState; /* where the service is in the start set being run, SS_*. */
    DWORD OpenHandles;
    DWORD StartPending; /* a thread is starting it. */
    /* for the recovery actions. */
    DWORD FailureCount;
    DWORD RestartBackoff;
    ULONGLONG LastFailureTick;
    PSECURITY_DESCRIPTOR Sd;
    NOTIFY *Notify;
    WNF_STATE_NAME StatusWnf;
    WNF_STATE_NAME ConfigWnf;
    ULONGLONG Stamp; /* when the state last changed, for notifications. */
};

struct IMAGE {
    IMAGE *Next;
    WCHAR *Key;       /* the command line, which share process services match on. */
    WCHAR *Account;   /* in comparable form, shared by every service of the process. */
    HANDLE Process;
    DWORD Pid;
    HANDLE Pipe;      /* the dispatcher's channel, NULL until it connects. */
    HANDLE PipeEvent; /* for the channel's overlapped i/o. */
    CRITICAL_SECTION ControlLock;
    HANDLE Wait;      /* the thread pool wait on the process. */
    DWORD Services;   /* running or starting in it. */
    BOOL Exited, Broken, Terminating;
    BOOL FirstSent;
    DWORD Type;
    BOOL Connected;
    DWORD Refs;
};

typedef struct SCHANDLE SCHANDLE;
struct SCHANDLE {
    SCHANDLE *Next;
    UINT64 Id;
    DWORD Kind;    /* SCH_* */
    DWORD Access;  /* granted, mapped. */
    SERVICE *Service;
    DWORD Flags;
};
#define SCH_MANAGER 1
#define SCH_SERVICE 2

struct CLIENT {
    CLIENT *Next;
    DWORD Pid;
    HANDLE Process;
    HANDLE Wait;
    SCHANDLE *Handles;
    BOOL Locking; /* holds the database lock. */
    BOOL Dead;    /* its process ended during a request. */
    DWORD Refs;
    NOTIFY *Notifies;
    HANDLE NotifyPipe; /* where notifications are written. */
    HANDLE NotifyEvent;
};

struct NOTIFY {
    NOTIFY *Next;     /* in the service's list. */
    NOTIFY *NextOfClient;
    CLIENT *Client;
    UINT64 Block;     /* chosen by the client. */
    SERVICE *Service; /* NULL for the manager. */
    DWORD Mask;
    DWORD Version;
    ULONGLONG Base;   /* the creation stamp or the state to compare with. */
    DWORD LastState;
    BOOL Queued;      /* completed, waiting to be written. */
    DWORD Status;
    DWORD Triggered;
    SERVICE_STATUS_PROCESS Process;
    WCHAR *Names;     /* multi sz, for created and deleted. */
    DWORD NamesChars;
    NOTIFY *NextQueued;
};

/* the states a service goes through in a start set, in windows' order. */
#define SS_NONE 0
#define SS_MARKED 1
#define SS_BUSY 2
#define SS_STARTED 3
#define SS_FAILED 4

/* what a start was asked for. */
#define START_WAIT 0x01
#define START_CLIENT 0x08
#define START_AUTO 0x10
#define START_RESTART 0x40
#define START_DELAYED 0x80

/* ------------------------------------------------------------------ globals */

extern CRITICAL_SECTION g_lock;
extern CONDITION_VARIABLE g_changed;
extern SERVICE *g_services;
extern BOOL g_shutdown;
extern BOOL g_database_ready;
extern DWORD g_control_timeout, g_handler_timeout, g_autostart_timeout;
extern BOOL g_autostart_running;
extern BOOL g_phase1_running;
extern DWORD g_start_timeout;
extern ULONGLONG g_stamp;

static inline void SvcCopyName(WCHAR *dst, const WCHAR *src, SIZE_T max)
{
    SIZE_T n = wcsnlen(src, max);
    memcpy(dst, src, n * sizeof(WCHAR));
    dst[n] = 0;
}

/* util.c */
void *SvcAlloc(SIZE_T size);
void *SvcAllocZero(SIZE_T size);
void SvcFree(void *p);
HANDLE SvcCreateWorldEvent(const WCHAR *name);
WCHAR *SvcDup(const WCHAR *s);
WCHAR *SvcDupN(const WCHAR *s, SIZE_T chars);
DWORD SvcMultiSzChars(const WCHAR *m);
BOOL SvcValidMultiSz(const WCHAR *m, DWORD chars);
UINT64 SvcNewId(void);
void SvcLog(const char *format, ...);
void SvcSleepChanged(DWORD ms);

/* db.c */
void DbLoadNames(void);
SERVICE *DbFind(const WCHAR *name);
SERVICE *DbFindByDisplay(const WCHAR *display);
BOOL DbLoadRecord(SERVICE *s);
DWORD DbCreate(const WCHAR *name, const WCHAR *display, DWORD type, DWORD start, DWORD error_control, const WCHAR *path,
               const WCHAR *group, DWORD *tag, const WCHAR *dependencies, DWORD dependencies_chars,
               const WCHAR *account, const WCHAR *password, SERVICE **out);
DWORD DbChange(SERVICE *s, DWORD type, DWORD start, DWORD error_control, const WCHAR *path, const WCHAR *group,
               DWORD *tag, const WCHAR *dependencies, DWORD dependencies_chars, const WCHAR *account,
               const WCHAR *password, const WCHAR *display);
DWORD DbCheckParameters(BOOL creating, const WCHAR *name, DWORD type, DWORD start, DWORD error_control,
                        const WCHAR *path, const WCHAR *group, const WCHAR *dependencies, DWORD dependencies_chars,
                        const WCHAR *account);
void DbRemove(SERVICE *s);
HKEY DbOpenKey(const WCHAR *name, REGSAM access, BOOL create);
WCHAR *DbReadString(HKEY key, const WCHAR *value, DWORD *chars);
WCHAR *DbReadMuiString(HKEY key, const WCHAR *value);
WCHAR *DbReadDisplayName(HKEY key);
BOOL DbReadDword(HKEY key, const WCHAR *value, DWORD *out);
DWORD DbWriteString(HKEY key, const WCHAR *value, const WCHAR *text, DWORD type);
DWORD DbWriteDword(HKEY key, const WCHAR *value, DWORD data);
const WCHAR *SvcDisplayName(const SERVICE *s);
BOOL DbDependsOn(SERVICE *s, SERVICE *other, DWORD depth);
void DbDependents(SERVICE *s, SERVICE ***list, DWORD *count, BOOL active_only);
DWORD DbReadFailureActions(SERVICE *s, SERVICE_FAILURE_ACTIONSW *actions, SC_ACTION *buffer, WCHAR **reboot,
                           WCHAR **command);
DWORD DbGroupIndex(const WCHAR *group);
BOOL DbGroupMember(const SERVICE *s, const WCHAR *group);
DWORD DbServiceSids(SERVICE *s);
BOOL DbDriverRunning(SERVICE *s);

/* run.c */
DWORD RunStart(SERVICE *s, DWORD count, const WCHAR *const *arguments, DWORD flags);
DWORD RunStartMany(SERVICE *const *roots, DWORD count, DWORD flags);
BOOL RunStartableNow(SERVICE *s);
BOOL RunMarkForStart(SERVICE *s);
void RunStartTimeoutInit(void);
DWORD RunControl(SERVICE *s, DWORD control, DWORD event_type, const void *event_data, DWORD event_size, DWORD *result);
DWORD RunSetStatus(UINT64 status_id, DWORD pid, const SERVICE_STATUS *status);
DWORD RunOpenChannel(HANDLE pipe, DWORD pid);
void RunChannelOpened(HANDLE pipe, DWORD pid, BOOL ok);
void RunStatusSnapshot(SERVICE *s, SERVICE_STATUS_PROCESS *out);
void RunStateChanged(SERVICE *s, DWORD old_state);
void RunStopAllForShutdown(void);
void RunProcessExited(IMAGE *image);
void RunScheduleRestart(SERVICE *s, DWORD delay);
BOOL RunStopSent(SERVICE *s);
BOOL RunImageExists(SERVICE *s);
DWORD RunWaitState(SERVICE *s, DWORD wanted, DWORD timeout);

/* notify.c */
void NotifyServiceChanged(SERVICE *s, DWORD old_state);
void NotifyServiceDeleting(SERVICE *s, BOOL gone);
void NotifyCreatedDeleted(const WCHAR *name, BOOL created);
void NotifyServiceConfigChanged(SERVICE *s);
void NotifyServiceFree(SERVICE *s);
DWORD NotifyGetWnfName(SERVICE *s, DWORD level, WNF_STATE_NAME *out);
DWORD NotifyRegister(CLIENT *client, SCHANDLE *handle, UINT64 block, DWORD mask, DWORD version, DWORD *status_out);
void NotifyClientGone(CLIENT *client);
DWORD NotifyAttach(CLIENT *client, HANDLE pipe);
void NotifyFlush(CLIENT *client);

/* access.c */
void AccessInit(void);
PSECURITY_DESCRIPTOR AccessDefaultServiceSd(void);
extern PSECURITY_DESCRIPTOR g_manager_sd;
extern GENERIC_MAPPING g_manager_mapping, g_service_mapping;
DWORD AccessCheckClient(HANDLE pipe, PSECURITY_DESCRIPTOR sd, DWORD desired, const GENERIC_MAPPING *mapping,
                        DWORD *granted, const WCHAR *object);
DWORD AccessClientName(HANDLE pipe, WCHAR *name, DWORD chars);
BOOL AccessClientIsAdmin(HANDLE pipe);
DWORD AccessReadSd(SERVICE *s);
DWORD AccessWriteSd(SERVICE *s);
DWORD AccessQuerySd(PSECURITY_DESCRIPTOR sd, DWORD information, void *out, DWORD size, DWORD *needed);
DWORD AccessSetSd(PSECURITY_DESCRIPTOR *sd, DWORD information, PSECURITY_DESCRIPTOR modification,
                  const GENERIC_MAPPING *mapping, HANDLE token);
DWORD AccessClientToken(HANDLE pipe, HANDLE *token);
HANDLE AccessServiceToken(SERVICE *s, DWORD *error);
PVOID AccessAcquirePrivilege(const WCHAR *name);
void AccessReleasePrivilege(PVOID state);
BOOL AccessOwnerAllowed(HANDLE token, PSID owner);

/* The RPC server uses the same impersonated-token access checks as the service-control pipe. */
#define SCM_RPC_CALLER ((HANDLE)(LONG_PTR)-10)
DWORD SecurityRpcCaller(HANDLE *token, DWORD *pid);
RPC_STATUS RPC_ENTRY SecurityRpcAuthorize(RPC_IF_HANDLE interface, void *context);
void LsaPolicyStart(void);
void SamStart(void);
void SspiRpcStart(void);
BOOL LsaMachineUser(BYTE sid[68], WCHAR name[64]);
DWORD SecurityRpcIdentity(BYTE sid[68], DWORD *pid, ULONGLONG *logon, DWORD *session);
BOOL SecurityRpcSameCaller(const BYTE sid[68], DWORD pid, ULONGLONG logon, DWORD session);
BOOL SecurityRpcLocalName(const WCHAR *name);
PSECURITY_DESCRIPTOR SecurityRpcEndpointSd(void);

/* Match the credential layout used by the LSARPC interface; existing local Credential Manager storage stays in place. */
typedef struct CRED_ATTRIBUTE {
    WCHAR *Keyword;
    DWORD Flags;
    DWORD ValueSize;
    BYTE *Value;
} CRED_ATTRIBUTE;
typedef struct CRED_RECORD {
    DWORD Flags, Type;
    WCHAR *TargetName, *Comment;
    FILETIME LastWritten;
    DWORD CredentialBlobSize;
    BYTE *CredentialBlob;
    DWORD Persist, AttributeCount;
    CRED_ATTRIBUTE *Attributes;
    WCHAR *TargetAlias, *UserName;
} CRED_RECORD;
typedef struct CRED_TARGET {
    WCHAR *TargetName, *NetbiosServerName, *DnsServerName, *NetbiosDomainName, *DnsDomainName, *DnsTreeName, *PackageName;
    DWORD Flags, CredTypeCount;
    DWORD *CredTypes;
} CRED_TARGET;

/* elevate.c: the broker for processes that need administrator rights. */
typedef struct ELEVATE_REQUEST {
    WCHAR *Application, *CommandLine, *Directory, *Desktop, *Title;
    DWORD CreationFlags, StartupFlags, Show;
    void *Environment; /* the caller's, used when the user's cannot be built. */
    BOOL Unelevated;   /* the limited half of the caller's token instead of the whole one. */
} ELEVATE_REQUEST;

typedef struct ELEVATE_RESULT {
    DWORD ProcessId, ThreadId, Elevation;
    UINT64 Process, Thread; /* handles in the client's process. */
} ELEVATE_RESULT;

DWORD ElevateLaunch(HANDLE pipe, DWORD pid, const ELEVATE_REQUEST *request, ELEVATE_RESULT *result);

/* lsa.c */
DWORD SspiPublish(HANDLE pipe, UCHAR *id);
DWORD SspiRedeem(DWORD pid, const UCHAR *id, UINT64 *handle);

/* boot.c */
void BootStart(void);
DWORD BootAcceptConfiguration(void);
void TriggerStart(void);
/* trigger.c: the triggers of the key of a service, as RQueryServiceConfigEx gives them. */
DWORD TriggerWriteInfo(HKEY service, SCM_WRITER *w);
void ShutdownInit(void);
void TimerAdd(DWORD delay, void (*callback)(void *), void *context);
void TimerInit(void);
/* nlasvc.c, srvsvc.c, wevtsvc.c: network location awareness and the server and event log rpc services. */
void SrvSvcStart(void);
void WevtSvcStart(void);
void NlaStart(void);
void NlaWaitRegistered(DWORD milliseconds);

/* main.c */
void MainWake(void);
void MainCollect(void);
void DpapiStart(void);
void entry(void);

/* the FailureActions registry value. */
typedef struct FAILURE_BLOB {
    DWORD ResetPeriod;
    DWORD RebootMessage; /* offsets from the start of the value. */
    DWORD Command;
    DWORD ActionCount;
    DWORD Actions;
} FAILURE_BLOB;

#endif
