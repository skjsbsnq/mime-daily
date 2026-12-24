#include "secur32_private.h"

#ifndef STATUS_NO_SUCH_PACKAGE
#define STATUS_NO_SUCH_PACKAGE ((NTSTATUS)0xC00000FEL)
#endif
#ifndef STATUS_NO_LOGON_SERVERS
#define STATUS_NO_LOGON_SERVERS ((NTSTATUS)0xC000005EL)
#endif
#ifndef TOKEN_QUERY
#define TOKEN_QUERY 0x0008u
#endif
#ifndef TOKEN_DUPLICATE
#define TOKEN_DUPLICATE 0x0002u
#endif
#ifndef TOKEN_USER_INFO_CLASS
#define TOKEN_USER_INFO_CLASS 1u
#endif
#ifndef TOKEN_STATISTICS_INFO_CLASS
#define TOKEN_STATISTICS_INFO_CLASS 10u
#endif

bool SchRandom(void *out, SIZE_T size);
SECURITYAPI NTSTATUS NTAPI LsaFreeReturnBuffer(PVOID buffer);

NTSYSCALLAPI NTSTATUS NTAPI NtDuplicateToken(
  HANDLE existing_token, ACCESS_MASK desired_access,
  POBJECT_ATTRIBUTES object_attributes, BOOLEAN effective_only,
  ULONG token_type, PHANDLE new_token);

typedef struct LSA_CONNECTION {
  struct LSA_CONNECTION *Next;
  ULONG Magic;
  BOOLEAN Trusted;
  CHAR Name[128];
} LSA_CONNECTION;

typedef struct LSA_POLICY_NOTIFY {
  struct LSA_POLICY_NOTIFY *Next;
  POLICY_NOTIFICATION_INFORMATION_CLASS Class;
  HANDLE Event;
} LSA_POLICY_NOTIFY;

typedef struct LSA_LAST_INTER_LOGON_INFO_RAW {
  LARGE_INTEGER LastSuccessfulLogon;
  LARGE_INTEGER LastFailedLogon;
  ULONG FailedAttemptCountSinceLastSuccessfulLogon;
} LSA_LAST_INTER_LOGON_INFO_RAW;

typedef struct SECURITY_LOGON_SESSION_DATA_RAW {
  ULONG Size;
  LUID LogonId;
  UNICODE_STRING UserName;
  UNICODE_STRING LogonDomain;
  UNICODE_STRING AuthenticationPackage;
  ULONG LogonType;
  ULONG Session;
  PVOID Sid;
  LARGE_INTEGER LogonTime;
  UNICODE_STRING LogonServer;
  UNICODE_STRING DnsDomainName;
  UNICODE_STRING Upn;
  ULONG UserFlags;
  LSA_LAST_INTER_LOGON_INFO_RAW LastLogonInfo;
  UNICODE_STRING LogonScript;
  UNICODE_STRING ProfilePath;
  UNICODE_STRING HomeDirectory;
  UNICODE_STRING HomeDirectoryDrive;
  LARGE_INTEGER LogoffTime;
  LARGE_INTEGER KickOffTime;
  LARGE_INTEGER PasswordLastSet;
  LARGE_INTEGER PasswordCanChange;
  LARGE_INTEGER PasswordMustChange;
} SECURITY_LOGON_SESSION_DATA_RAW;

typedef struct SECURITY_USER_DATA_RAW {
  UNICODE_STRING UserName;
  UNICODE_STRING LogonDomainName;
  UNICODE_STRING LogonServer;
  PVOID Sid;
} SECURITY_USER_DATA_RAW;

typedef struct MSV1_0_INTERACTIVE_PROFILE_RAW {
  ULONG MessageType;
  USHORT LogonCount;
  USHORT BadPasswordCount;
  LARGE_INTEGER LogonTime;
  LARGE_INTEGER LogoffTime;
  LARGE_INTEGER KickOffTime;
  LARGE_INTEGER PasswordLastSet;
  LARGE_INTEGER PasswordCanChange;
  LARGE_INTEGER PasswordMustChange;
  UNICODE_STRING LogonScript;
  UNICODE_STRING HomeDirectory;
  UNICODE_STRING FullName;
  UNICODE_STRING ProfilePath;
  UNICODE_STRING HomeDirectoryDrive;
  UNICODE_STRING LogonServer;
  ULONG UserFlags;
} MSV1_0_INTERACTIVE_PROFILE_RAW;

typedef struct MSV1_0_INTERACTIVE_LOGON_RAW {
  ULONG MessageType;
  UNICODE_STRING LogonDomainName;
  UNICODE_STRING UserName;
  UNICODE_STRING Password;
} MSV1_0_INTERACTIVE_LOGON_RAW;

typedef struct TOKEN_STATISTICS_RAW {
  LUID TokenId;
  LUID AuthenticationId;
  LARGE_INTEGER ExpirationTime;
  ULONG TokenType;
  ULONG ImpersonationLevel;
  ULONG DynamicCharged;
  ULONG DynamicAvailable;
  ULONG GroupCount;
  ULONG PrivilegeCount;
  LUID ModifiedId;
} TOKEN_STATISTICS_RAW;

typedef struct QUOTA_LIMITS_RAW {
  SIZE_T PagedPoolLimit;
  SIZE_T NonPagedPoolLimit;
  SIZE_T MinimumWorkingSetSize;
  SIZE_T MaximumWorkingSetSize;
  SIZE_T PagefileLimit;
  LARGE_INTEGER TimeLimit;
} QUOTA_LIMITS_RAW;

typedef struct LSA_AUTH_PACKAGE {
  ULONG Id;
  PCSTR Name;
  PCSTR Alias;
} LSA_AUTH_PACKAGE;

static const LSA_AUTH_PACKAGE g_lsa_packages[] = {
  {1, "MICROSOFT_AUTHENTICATION_PACKAGE_V1_0", "MSV1_0"},
  {2, "Negotiate", "NEGOEXTS"},
  {3, "Kerberos", nullptr},
  {4, "Schannel", "Microsoft Unified Security Protocol Provider"},
  {5, "WDIGEST", "WDigest"},
  {6, "CloudAP", nullptr},
  {7, "TSSSP", nullptr},
  {8, "pku2u", nullptr},
  {9, "CREDSSP", nullptr},
};

#define LSA_CONN_MAGIC 0x4C534143u

static SRWLOCK g_lsa_lock = SRWLOCK_INIT;
static LSA_CONNECTION *g_lsa_conns;
static LSA_POLICY_NOTIFY *g_lsa_notifies;
static LONG g_lsa_luid_seq = 0x10000;

static PVOID lsa_alloc_vm(SIZE_T size)
{
  PVOID base = nullptr;
  SIZE_T region = size ? size : 1;
  NTSTATUS st = NtAllocateVirtualMemory(
    NtCurrentProcess(), &base, 0, &region, MEM_COMMIT | MEM_RESERVE,
    PAGE_READWRITE);
  if (!NT_SUCCESS(st)) {
    return nullptr;
  }
  return base;
}

static bool lsa_valid_handle(HANDLE handle)
{
  if (!handle || handle == INVALID_HANDLE_VALUE) {
    return false;
  }

  bool ok = false;
  AcquireSRWLockShared(&g_lsa_lock);
  for (LSA_CONNECTION *c = g_lsa_conns; c; c = c->Next) {
    if ((HANDLE)c == handle && c->Magic == LSA_CONN_MAGIC) {
      ok = true;
      break;
    }
  }
  ReleaseSRWLockShared(&g_lsa_lock);
  return ok;
}

static NTSTATUS lsa_create_handle(
  BOOLEAN trusted, PLSA_STRING name, PHANDLE handle)
{
  LSA_CONNECTION *c = SecHeapAlloc(sizeof(*c));
  if (!c) {
    return STATUS_NO_MEMORY;
  }
  memset(c, 0, sizeof(*c));
  c->Magic = LSA_CONN_MAGIC;
  c->Trusted = trusted;
  if (name && name->Buffer && name->Length) {
    ULONG copy = name->Length < sizeof(c->Name) - 1
                   ? name->Length
                   : (ULONG)(sizeof(c->Name) - 1);
    memcpy(c->Name, name->Buffer, copy);
  }

  AcquireSRWLockExclusive(&g_lsa_lock);
  c->Next = g_lsa_conns;
  g_lsa_conns = c;
  ReleaseSRWLockExclusive(&g_lsa_lock);

  *handle = (HANDLE)c;
  return STATUS_SUCCESS;
}

static bool lsa_str_eq_ci(const LSA_STRING *s, PCSTR lit)
{
  if (!lit) {
    return false;
  }
  SIZE_T len = strlen(lit);
  if (s->Length != len) {
    return false;
  }
  for (SIZE_T i = 0; i < len; i++) {
    int a = (UCHAR)s->Buffer[i];
    int b = (UCHAR)lit[i];
    if (a >= 'A' && a <= 'Z') {
      a += 'a' - 'A';
    }
    if (b >= 'A' && b <= 'Z') {
      b += 'a' - 'A';
    }
    if (a != b) {
      return false;
    }
  }
  return true;
}

static void copy_wide_str(PWSTR dst, ULONG cap, PCWSTR src)
{
  ULONG i = 0;
  for (; src && src[i] && i + 1 < cap; i++) {
    dst[i] = src[i];
  }
  dst[i] = 0;
}

static bool current_token_auth_id(LUID *out_luid)
{
  HANDLE token = nullptr;
  NTSTATUS st = NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, &token);
  if (!NT_SUCCESS(st)) {
    return false;
  }
  TOKEN_STATISTICS_RAW stats;
  ULONG ret = 0;
  st = NtQueryInformationToken(
    token, TOKEN_STATISTICS_INFO_CLASS, &stats, sizeof(stats), &ret);
  NtClose(token);
  if (!NT_SUCCESS(st)) {
    return false;
  }
  *out_luid = stats.AuthenticationId;
  return true;
}

static ULONG current_token_sid(BYTE *buf, ULONG cap)
{
  HANDLE token = nullptr;
  NTSTATUS st = NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, &token);
  if (!NT_SUCCESS(st)) {
    return 0;
  }
  BYTE raw[128];
  ULONG ret = 0;
  st = NtQueryInformationToken(
    token, TOKEN_USER_INFO_CLASS, raw, sizeof(raw), &ret);
  NtClose(token);
  if (!NT_SUCCESS(st)) {
    return 0;
  }
  PVOID sid = *(PVOID *)raw;
  if (!sid) {
    return 0;
  }
  BYTE sub_count = ((const BYTE *)sid)[1];
  ULONG sid_len = 8u + 4u * (ULONG)sub_count;
  if (sid_len > cap) {
    return 0;
  }
  memcpy(buf, sid, sid_len);
  return sid_len;
}

static ULONG make_nt_authority_sid(BYTE *buf, ULONG sub_auth)
{
  buf[0] = 1;
  buf[1] = 1;
  buf[2] = 0;
  buf[3] = 0;
  buf[4] = 0;
  buf[5] = 0;
  buf[6] = 0;
  buf[7] = 5;
  memcpy(buf + 8, &sub_auth, sizeof(sub_auth));
  return 12;
}

static LARGE_INTEGER machine_boot_time(void)
{
  struct {
    LARGE_INTEGER BootTime;
    LARGE_INTEGER CurrentTime;
    BYTE Rest[32];
  } tod = {};
  if (NT_SUCCESS(NtQuerySystemInformation(
        SystemTimeOfDayInformation, &tod, sizeof(tod), nullptr))) {
    return tod.BootTime;
  }
  LARGE_INTEGER zero = {};
  return zero;
}

static bool describe_logon_luid(
  const LUID *luid, PWSTR user, ULONG user_cap, PWSTR domain,
  ULONG domain_cap, PWSTR server, ULONG server_cap, PULONG logon_type,
  PULONG session_id, BYTE *sid_buf, PULONG sid_len)
{
  WCHAR comp[64];
  SecComputerName(comp, RTL_NUMBER_OF(comp));
  copy_wide_str(server, server_cap, comp);

  if (luid->HighPart == 0 && luid->LowPart == 0x3E7u) {
    copy_wide_str(user, user_cap, comp);
    ULONG ulen = (ULONG)wcslen(user);
    if (ulen + 2 < user_cap) {
      user[ulen] = L'$';
      user[ulen + 1] = 0;
    }
    copy_wide_str(domain, domain_cap, L"NT AUTHORITY");
    *logon_type = 0;
    *session_id = 0;
    *sid_len = make_nt_authority_sid(sid_buf, 18);
    return true;
  }
  if (luid->HighPart == 0 && luid->LowPart == 0x3E5u) {
    copy_wide_str(user, user_cap, L"LOCAL SERVICE");
    copy_wide_str(domain, domain_cap, L"NT AUTHORITY");
    *logon_type = 5;
    *session_id = 0;
    *sid_len = make_nt_authority_sid(sid_buf, 19);
    return true;
  }
  if (luid->HighPart == 0 && luid->LowPart == 0x3E4u) {
    copy_wide_str(user, user_cap, L"NETWORK SERVICE");
    copy_wide_str(domain, domain_cap, L"NT AUTHORITY");
    *logon_type = 5;
    *session_id = 0;
    *sid_len = make_nt_authority_sid(sid_buf, 20);
    return true;
  }

  LUID cur = {};
  if (current_token_auth_id(&cur) && cur.LowPart == luid->LowPart &&
      cur.HighPart == luid->HighPart) {
    bool is_sys = false;
    SecUserName(user, user_cap, &is_sys);
    if (!user[0]) {
      copy_wide_str(user, user_cap, L"User");
    }
    copy_wide_str(domain, domain_cap, comp);
    *logon_type = 2;
    *session_id = NtCurrentPeb()->SessionId;
    *sid_len = current_token_sid(sid_buf, 68);
    if (!*sid_len) {
      *sid_len = make_nt_authority_sid(sid_buf, 18);
    }
    return true;
  }

  return false;
}

static PWSTR pack_ustr(UNICODE_STRING *dst, PCWSTR src, PWSTR cursor)
{
  SIZE_T chars = wcslen(src);
  SIZE_T bytes = chars * sizeof(WCHAR);
  memcpy(cursor, src, (chars + 1) * sizeof(WCHAR));
  dst->Length = (USHORT)bytes;
  dst->MaximumLength = (USHORT)(bytes + sizeof(WCHAR));
  dst->Buffer = cursor;
  return cursor + chars + 1;
}

SECURITYAPI NTSTATUS NTAPI LsaConnectUntrusted(PHANDLE handle)
{
  if (!handle) {
    return STATUS_INVALID_PARAMETER;
  }
  return lsa_create_handle(FALSE, nullptr, handle);
}

SECURITYAPI NTSTATUS NTAPI LsaRegisterLogonProcess(
  PLSA_STRING name, PHANDLE handle, PLSA_OPERATIONAL_MODE mode)
{
  if (!name || !handle) {
    return STATUS_INVALID_PARAMETER;
  }
  if (name->Length > 127) {
    return STATUS_NAME_TOO_LONG;
  }
  if (mode) {
    *mode = 0;
  }
  return lsa_create_handle(TRUE, name, handle);
}

SECURITYAPI NTSTATUS NTAPI LsaDeregisterLogonProcess(HANDLE handle)
{
  if (!handle || handle == INVALID_HANDLE_VALUE) {
    return STATUS_INVALID_HANDLE;
  }

  LSA_CONNECTION *removed = nullptr;
  AcquireSRWLockExclusive(&g_lsa_lock);
  for (LSA_CONNECTION **p = &g_lsa_conns; *p; p = &(*p)->Next) {
    if ((HANDLE)*p == handle && (*p)->Magic == LSA_CONN_MAGIC) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_lsa_lock);

  if (!removed) {
    return STATUS_INVALID_HANDLE;
  }
  removed->Magic = 0;
  SecHeapFree(removed);
  return STATUS_SUCCESS;
}

SECURITYAPI NTSTATUS NTAPI LsaLookupAuthenticationPackage(
  HANDLE handle, PLSA_STRING name, PULONG package)
{
  if (!name || !name->Buffer) {
    return STATUS_INVALID_PARAMETER;
  }
  if (name->Length > 127) {
    return STATUS_NAME_TOO_LONG;
  }
  if (package) {
    *package = 0;
  }
  if (!lsa_valid_handle(handle)) {
    return STATUS_INVALID_HANDLE;
  }

  for (ULONG i = 0; i < RTL_NUMBER_OF(g_lsa_packages); i++) {
    if (lsa_str_eq_ci(name, g_lsa_packages[i].Name) ||
        lsa_str_eq_ci(name, g_lsa_packages[i].Alias)) {
      if (package) {
        *package = g_lsa_packages[i].Id;
      }
      return STATUS_SUCCESS;
    }
  }
  return STATUS_NO_SUCH_PACKAGE;
}

SECURITYAPI NTSTATUS NTAPI LsaCallAuthenticationPackage(
  HANDLE handle, ULONG package, PVOID submit, ULONG submit_length,
  PVOID *result, PULONG result_length, PNTSTATUS protocol_status)
{
  if (result) {
    *result = nullptr;
  }
  if (result_length) {
    *result_length = 0;
  }
  if (protocol_status) {
    *protocol_status = STATUS_SUCCESS;
  }
  if (!lsa_valid_handle(handle)) {
    return STATUS_INVALID_HANDLE;
  }
  if (submit_length && !submit) {
    return STATUS_INVALID_PARAMETER;
  }
  if (package < 1 || package > RTL_NUMBER_OF(g_lsa_packages)) {
    return STATUS_NO_SUCH_PACKAGE;
  }
  if (submit_length < sizeof(ULONG)) {
    return STATUS_INVALID_PARAMETER;
  }

  ULONG msg_type = *(const ULONG *)submit;
  if (package == 1 && msg_type == 0) {
    struct {
      ULONG MessageType;
      UCHAR Challenge[8];
    } *resp = lsa_alloc_vm(16);
    if (!resp) {
      return STATUS_NO_MEMORY;
    }
    resp->MessageType = 0;
    if (!SchRandom(resp->Challenge, sizeof(resp->Challenge))) {
      LsaFreeReturnBuffer(resp);
      return STATUS_UNSUCCESSFUL;
    }
    if (result) {
      *result = resp;
    }
    if (result_length) {
      *result_length = sizeof(*resp);
    }
    return STATUS_SUCCESS;
  }

  if (package == 3 && (msg_type == 1 || msg_type == 14)) {
    struct {
      ULONG MessageType;
      ULONG CountOfTickets;
    } *resp = lsa_alloc_vm(sizeof(ULONG) * 2);
    if (!resp) {
      return STATUS_NO_MEMORY;
    }
    resp->MessageType = msg_type;
    resp->CountOfTickets = 0;
    if (result) {
      *result = resp;
    }
    if (result_length) {
      *result_length = sizeof(*resp);
    }
    return STATUS_SUCCESS;
  }

  if (package == 3 && msg_type == 6) {
    return STATUS_SUCCESS;
  }

  if (protocol_status) {
    *protocol_status = package == 3 ? STATUS_NO_LOGON_SERVERS
                                    : STATUS_NOT_SUPPORTED;
  }
  return STATUS_SUCCESS;
}

SECURITYAPI NTSTATUS NTAPI LsaLogonUser(
  HANDLE handle, PLSA_STRING origin, SECURITY_LOGON_TYPE type, ULONG package,
  PVOID information, ULONG information_length, PVOID local_groups,
  PVOID source, PVOID *profile, PULONG profile_length, PSSPI_LUID logon_id,
  PHANDLE token, PVOID quotas, PNTSTATUS sub_status)
{
  if (profile) {
    *profile = nullptr;
  }
  if (profile_length) {
    *profile_length = 0;
  }
  if (token) {
    *token = nullptr;
  }
  if (sub_status) {
    *sub_status = STATUS_SUCCESS;
  }
  if (!lsa_valid_handle(handle)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!origin || !information || !token || !logon_id ||
      information_length < sizeof(ULONG)) {
    return STATUS_INVALID_PARAMETER;
  }
  if (package < 1 || package > RTL_NUMBER_OF(g_lsa_packages)) {
    return STATUS_NO_SUCH_PACKAGE;
  }

  ULONG msg_type = *(const ULONG *)information;
  if ((package != 1 && package != 2) ||
      (msg_type != 2 && msg_type != 12 && msg_type != 13)) {
    if (sub_status) {
      *sub_status = STATUS_LOGON_FAILURE;
    }
    return STATUS_LOGON_FAILURE;
  }

  if (msg_type == 2 &&
      information_length >= sizeof(MSV1_0_INTERACTIVE_LOGON_RAW)) {
    const MSV1_0_INTERACTIVE_LOGON_RAW *il =
      (const MSV1_0_INTERACTIVE_LOGON_RAW *)information;
    WCHAR cur_user[128];
    bool is_sys = false;
    SecUserName(cur_user, RTL_NUMBER_OF(cur_user), &is_sys);
    if (il->UserName.Length && il->UserName.Buffer && cur_user[0]) {
      SIZE_T n = il->UserName.Length / sizeof(WCHAR);
      if (n != wcslen(cur_user) ||
          _wcsnicmp(il->UserName.Buffer, cur_user, n)) {
        if (sub_status) {
          *sub_status = STATUS_LOGON_FAILURE;
        }
        return STATUS_LOGON_FAILURE;
      }
    }
  }

  HANDLE proc_token = nullptr;
  NTSTATUS st = NtOpenProcessToken(
    NtCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &proc_token);
  if (!NT_SUCCESS(st)) {
    return st;
  }

  HANDLE dup = nullptr;
  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(&oa, nullptr, 0, nullptr, nullptr);
  st = NtDuplicateToken(
    proc_token, MAXIMUM_ALLOWED, &oa, FALSE, 1, &dup);
  NtClose(proc_token);
  if (!NT_SUCCESS(st)) {
    return st;
  }

  LUID auth_id = {};
  if (!current_token_auth_id(&auth_id)) {
    auth_id.LowPart = (ULONG)InterlockedIncrement(&g_lsa_luid_seq);
    auth_id.HighPart = 0;
  }
  *(LUID *)logon_id = auth_id;
  *token = dup;

  if (quotas) {
    QUOTA_LIMITS_RAW *q = (QUOTA_LIMITS_RAW *)quotas;
    memset(q, 0, sizeof(*q));
  }

  if (profile && profile_length) {
    WCHAR comp[64];
    SecComputerName(comp, RTL_NUMBER_OF(comp));
    SIZE_T str_bytes = (wcslen(comp) + 6) * sizeof(WCHAR);
    SIZE_T total = sizeof(MSV1_0_INTERACTIVE_PROFILE_RAW) + str_bytes;
    MSV1_0_INTERACTIVE_PROFILE_RAW *p = lsa_alloc_vm(total);
    if (p) {
      PWSTR cursor = (PWSTR)(p + 1);
      p->MessageType = 2;
      p->LogonCount = 1;
      p->LogonTime = machine_boot_time();
      cursor = pack_ustr(&p->LogonScript, L"", cursor);
      cursor = pack_ustr(&p->HomeDirectory, L"", cursor);
      cursor = pack_ustr(&p->FullName, L"", cursor);
      cursor = pack_ustr(&p->ProfilePath, L"", cursor);
      cursor = pack_ustr(&p->HomeDirectoryDrive, L"", cursor);
      pack_ustr(&p->LogonServer, comp, cursor);
      *profile = p;
      *profile_length = (ULONG)total;
    }
  }

  return STATUS_SUCCESS;
}

/* lsa returns its buffers as virtual memory mapped into the client. */
SECURITYAPI NTSTATUS NTAPI LsaFreeReturnBuffer(PVOID buffer)
{
  if (!buffer) {
    return STATUS_SUCCESS;
  }
  SIZE_T size = 0;
  return NtFreeVirtualMemory(NtCurrentProcess(), &buffer, &size, MEM_RELEASE);
}

SECURITYAPI NTSTATUS NTAPI LsaEnumerateLogonSessions(
  PULONG count, PSSPI_LUID *sessions)
{
  if (!count || !sessions) {
    return STATUS_INVALID_PARAMETER;
  }

  LUID list[4];
  ULONG n = 0;
  list[n++] = (LUID){0x3E7u, 0};
  list[n++] = (LUID){0x3E5u, 0};
  list[n++] = (LUID){0x3E4u, 0};

  LUID cur = {};
  if (current_token_auth_id(&cur) &&
      !(cur.HighPart == 0 &&
        (cur.LowPart == 0x3E7u || cur.LowPart == 0x3E5u ||
         cur.LowPart == 0x3E4u))) {
    list[n++] = cur;
  }

  LUID *out = lsa_alloc_vm(n * sizeof(LUID));
  if (!out) {
    return STATUS_NO_MEMORY;
  }
  memcpy(out, list, n * sizeof(LUID));
  *count = n;
  *sessions = out;
  return STATUS_SUCCESS;
}

SECURITYAPI NTSTATUS NTAPI LsaGetLogonSessionData(
  PSSPI_LUID logon_id, PVOID *data)
{
  if (!logon_id || !data) {
    return STATUS_INVALID_PARAMETER;
  }
  *data = nullptr;

  WCHAR user[128] = {};
  WCHAR domain[128] = {};
  WCHAR server[128] = {};
  BYTE sid_buf[68] = {};
  ULONG logon_type = 0;
  ULONG session_id = 0;
  ULONG sid_len = 0;

  const LUID *id = (const LUID *)logon_id;
  if (!describe_logon_luid(
        id, user, RTL_NUMBER_OF(user), domain, RTL_NUMBER_OF(domain),
        server, RTL_NUMBER_OF(server), &logon_type, &session_id, sid_buf,
        &sid_len)) {
    return STATUS_NO_SUCH_LOGON_SESSION;
  }

  static const WCHAR pkg[] = L"NTLM";
  SIZE_T str_chars = wcslen(user) + 1 + wcslen(domain) + 1 +
                     RTL_NUMBER_OF(pkg) + wcslen(server) + 1 + 8;
  SIZE_T total = sizeof(SECURITY_LOGON_SESSION_DATA_RAW) + sid_len + 8 +
                 str_chars * sizeof(WCHAR);

  SECURITY_LOGON_SESSION_DATA_RAW *out = lsa_alloc_vm(total);
  if (!out) {
    return STATUS_NO_MEMORY;
  }

  BYTE *sid_dst = (BYTE *)(out + 1);
  memcpy(sid_dst, sid_buf, sid_len);
  PWSTR cursor = (PWSTR)(sid_dst + ((sid_len + 7u) & ~7u));

  out->Size = sizeof(*out);
  out->LogonId = *id;
  out->LogonType = logon_type;
  out->Session = session_id;
  out->Sid = sid_dst;
  out->LogonTime = machine_boot_time();
  cursor = pack_ustr(&out->UserName, user, cursor);
  cursor = pack_ustr(&out->LogonDomain, domain, cursor);
  cursor = pack_ustr(&out->AuthenticationPackage, pkg, cursor);
  cursor = pack_ustr(&out->LogonServer, server, cursor);
  cursor = pack_ustr(&out->DnsDomainName, L"", cursor);
  cursor = pack_ustr(&out->Upn, L"", cursor);
  cursor = pack_ustr(&out->LogonScript, L"", cursor);
  cursor = pack_ustr(&out->ProfilePath, L"", cursor);
  cursor = pack_ustr(&out->HomeDirectory, L"", cursor);
  pack_ustr(&out->HomeDirectoryDrive, L"", cursor);

  *data = out;
  return STATUS_SUCCESS;
}

SECURITYAPI NTSTATUS NTAPI LsaRegisterPolicyChangeNotification(
  POLICY_NOTIFICATION_INFORMATION_CLASS klass, HANDLE event)
{
  if (!event || event == INVALID_HANDLE_VALUE || klass < 1 || klass > 6) {
    return STATUS_INVALID_PARAMETER;
  }

  LSA_POLICY_NOTIFY *entry = SecHeapAlloc(sizeof(*entry));
  if (!entry) {
    return STATUS_NO_MEMORY;
  }
  entry->Class = klass;
  entry->Event = event;

  AcquireSRWLockExclusive(&g_lsa_lock);
  entry->Next = g_lsa_notifies;
  g_lsa_notifies = entry;
  ReleaseSRWLockExclusive(&g_lsa_lock);
  return STATUS_SUCCESS;
}

SECURITYAPI NTSTATUS NTAPI LsaUnregisterPolicyChangeNotification(
  POLICY_NOTIFICATION_INFORMATION_CLASS klass, HANDLE event)
{
  if (!event || event == INVALID_HANDLE_VALUE || klass < 1 || klass > 6) {
    return STATUS_INVALID_PARAMETER;
  }

  LSA_POLICY_NOTIFY *removed = nullptr;
  AcquireSRWLockExclusive(&g_lsa_lock);
  for (LSA_POLICY_NOTIFY **p = &g_lsa_notifies; *p; p = &(*p)->Next) {
    if ((*p)->Class == klass && (*p)->Event == event) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_lsa_lock);

  if (!removed) {
    return STATUS_INVALID_PARAMETER;
  }
  SecHeapFree(removed);
  return STATUS_SUCCESS;
}

SECURITYAPI NTSTATUS NTAPI GetSecurityUserInfo(
  PSSPI_LUID logon_id, ULONG flags, PVOID *information)
{
  if (!information) {
    return STATUS_INVALID_PARAMETER;
  }
  *information = nullptr;

  LUID target = {};
  if (logon_id) {
    target = *(const LUID *)logon_id;
  }
  else if (!current_token_auth_id(&target)) {
    return STATUS_NO_SUCH_LOGON_SESSION;
  }

  WCHAR user[128] = {};
  WCHAR domain[128] = {};
  WCHAR server[128] = {};
  BYTE sid_buf[68] = {};
  ULONG logon_type = 0;
  ULONG session_id = 0;
  ULONG sid_len = 0;

  if (!describe_logon_luid(
        &target, user, RTL_NUMBER_OF(user), domain, RTL_NUMBER_OF(domain),
        server, RTL_NUMBER_OF(server), &logon_type, &session_id, sid_buf,
        &sid_len)) {
    return STATUS_NO_SUCH_LOGON_SESSION;
  }

  SIZE_T str_chars = wcslen(user) + 1 + wcslen(domain) + 1 +
                     wcslen(server) + 1;
  SIZE_T total = sizeof(SECURITY_USER_DATA_RAW) + sid_len + 8 +
                 str_chars * sizeof(WCHAR);
  SECURITY_USER_DATA_RAW *out = lsa_alloc_vm(total);
  if (!out) {
    return STATUS_NO_MEMORY;
  }

  BYTE *sid_dst = (BYTE *)(out + 1);
  memcpy(sid_dst, sid_buf, sid_len);
  PWSTR cursor = (PWSTR)(sid_dst + ((sid_len + 7u) & ~7u));

  out->Sid = sid_dst;
  cursor = pack_ustr(&out->UserName, user, cursor);
  cursor = pack_ustr(&out->LogonDomainName, domain, cursor);
  pack_ustr(&out->LogonServer, server, cursor);

  *information = out;
  return STATUS_SUCCESS;
}

/*
 * what a thread tells lsa about its next call, kept until SeciFreeCallContext. sspicli 26300 keeps 48 bytes: the
 * socket address of the peer in the first 32, then the flags, then the name of the target.
 */
typedef struct SEC_CALL_DATA {
    UCHAR Address[32];
    ULONG Flags;
    PWSTR Target;
} SEC_CALL_DATA;

SECURITYAPI void SEC_ENTRY SeciFreeCallContext(void);

static SEC_CALL_DATA *call_data(PBOOL allocated)
{
    *allocated = FALSE;
    if (SecTlsCallData == TLS_OUT_OF_INDEXES)
        return nullptr;
    SEC_CALL_DATA *data = TlsGetValue(SecTlsCallData);
    if (data)
        return data;
    data = LocalAlloc(LPTR, sizeof(*data));
    if (data && TlsSetValue(SecTlsCallData, data)) {
        *allocated = TRUE;
        return data;
    }
    LocalFree(data);
    return nullptr;
}

SECURITYAPI SECURITY_STATUS SEC_ENTRY SeciAllocateAndSetCallFlags(ULONG flags, PBOOL allocated)
{
    if (!allocated)
        return SEC_E_INVALID_PARAMETER;
    SEC_CALL_DATA *data = call_data(allocated);
    if (!data)
        return SEC_E_INSUFFICIENT_MEMORY;
    data->Flags = flags;
    return SEC_E_OK;
}

/*
 * as sspicli 26300: an address or a name is needed, an address longer than its 32 bytes is answered as no memory,
 * the name replaces the one kept and the address is left alone when none comes. wininet calls it with the peer
 * and the host before each step of a handshake.
 */
SECURITYAPI SECURITY_STATUS SEC_ENTRY SeciAllocateAndSetCallTarget(PVOID address, ULONG length, PCWSTR target,
                                                                   PBOOL allocated)
{
    SIZE_T characters = target ? wcslen(target) : 0;
    if ((!address && !characters) || !allocated)
        return SEC_E_INVALID_PARAMETER;
    *allocated = FALSE;
    if (address && length > sizeof(((SEC_CALL_DATA *)nullptr)->Address))
        return SEC_E_INSUFFICIENT_MEMORY;
    SEC_CALL_DATA *data = call_data(allocated);
    if (!data)
        return SEC_E_INSUFFICIENT_MEMORY;
    if (characters) {
        LocalFree(data->Target);
        data->Target = LocalAlloc(LPTR, (characters + 1) * sizeof(WCHAR));
        if (!data->Target) {
            if (*allocated)
                SeciFreeCallContext();
            *allocated = FALSE;
            return SEC_E_INSUFFICIENT_MEMORY;
        }
        memcpy(data->Target, target, characters * sizeof(WCHAR));
    }
    if (address)
        memcpy(data->Address, address, length);
    return SEC_E_OK;
}

SECURITYAPI SECURITY_STATUS SEC_ENTRY SeciAllocateAndSetIPAddress(PVOID address, SIZE_T length, PBOOL allocated)
{
    return SeciAllocateAndSetCallTarget(address, (ULONG)length, nullptr, allocated);
}

SECURITYAPI void SEC_ENTRY SeciFreeCallContext(void)
{
    if (SecTlsCallData == TLS_OUT_OF_INDEXES)
        return;
    SEC_CALL_DATA *data = TlsGetValue(SecTlsCallData);
    if (!data)
        return;
    LocalFree(data->Target);
    LocalFree(data);
    TlsSetValue(SecTlsCallData, nullptr);
}

/* the packed form kerberos and ntlm keep with credential manager targets; not implemented. */
SECURITYAPI NTSTATUS NTAPI CredMarshalTargetInfo(PVOID target, PUSHORT *buffer, PULONG size)
{
    if (buffer)
        *buffer = nullptr;
    return STATUS_NOT_SUPPORTED;
}

SECURITYAPI NTSTATUS NTAPI CredUnmarshalTargetInfo(PUSHORT buffer, ULONG size, PVOID *target, PULONG target_size)
{
    /* the trailer must exceed its 12 bytes, hold whole characters and not wrap. */
    if (!buffer || size <= 12 || (size & 1) || (ULONG_PTR)buffer + size < (ULONG_PTR)buffer)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_SUPPORTED;
}
