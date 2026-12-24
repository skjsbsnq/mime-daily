/* built-in software restriction levels; custom policies and lower-trust sandboxes are not implemented. */
#include "advapi32_private.h"

#define SAFER_DISALLOWED 0
#define SAFER_NORMALUSER 0x20000
#define SAFER_FULLYTRUSTED 0x40000
#define SAFER_NULL_IF_EQUAL 1
#define SAFER_COMPARE_ONLY 2
#define SAFER_MAKE_INERT 4
#define SAFER_WANT_FLAGS 8
#define SAFER_HASH_MD5 0x8003
#define SAFER_HASH_SHA256 0x800C

typedef struct SAFER_LEVEL {
    struct SAFER_LEVEL *Next;
    HANDLE Handle;
    DWORD Level, Scope;
} SAFER_LEVEL;

static RTL_SRWLOCK g_safer_lock;
static SAFER_LEVEL *g_safer_levels;
static ULONG g_safer_sequence;

ADVAPI BOOL WINAPI SaferCreateLevel(DWORD scope, DWORD level, DWORD flags, PHANDLE result, PVOID reserved)
{
    if (!result)
        return AdvSetStatus(STATUS_ACCESS_VIOLATION);
    if (scope != 1 && scope != 2)
        return AdvSetStatus(STATUS_INVALID_PARAMETER);
    if (flags & 6)
        return AdvSetStatus(STATUS_NOT_IMPLEMENTED);
    if (level != SAFER_DISALLOWED && level != SAFER_NORMALUSER && level != SAFER_FULLYTRUSTED) {
        AdvSetError(level == 0x1000 || level == 0x10000 ? ERROR_NOT_SUPPORTED : ERROR_NOT_FOUND);
        return FALSE;
    }
    SAFER_LEVEL *entry = AdvAlloc(sizeof(*entry));
    if (!entry)
        return AdvSetStatus(STATUS_NO_MEMORY);
    RtlAcquireSRWLockExclusive(&g_safer_lock);
    if (g_safer_sequence == 0xffffff) {
        RtlReleaseSRWLockExclusive(&g_safer_lock);
        AdvFree(entry);
        return AdvSetStatus(STATUS_NO_MEMORY);
    }
    entry->Handle = (HANDLE)(ULONG_PTR)(0x74000000 | ++g_safer_sequence);
    entry->Level = level;
    entry->Scope = scope;
    entry->Next = g_safer_levels;
    g_safer_levels = entry;
    *result = entry->Handle;
    RtlReleaseSRWLockExclusive(&g_safer_lock);
    return TRUE;
}

/*
 * no policy is set, so every code is identified at the level a user is given by default: unrestricted. the last
 * argument is nothing or the name of the policy kind, such as the one of scripts.
 */
ADVAPI BOOL WINAPI SaferIdentifyLevel(DWORD count, PVOID records, PHANDLE result, PVOID reserved)
{
    if (!result || (count && !records))
        return AdvSetStatus(STATUS_INVALID_PARAMETER);
    /* the size of SAFER_CODE_PROPERTIES leads the record. */
    if (count && !*(DWORD *)records)
        return AdvSetStatus(STATUS_INVALID_PARAMETER);
    return SaferCreateLevel(1, SAFER_FULLYTRUSTED, 1, result, nullptr);
}

/*
 * wintrust looks the hash of an image up in the hash rules of the policy. the hash is md5 or sha256, and with no
 * policy no rule matches.
 */
ADVAPI BOOL WINAPI SaferiSearchMatchingHashRules(DWORD algorithm, PBYTE hash, DWORD size, DWORD image_size,
                                                 PDWORD level, PDWORD flags)
{
    BOOL known = (algorithm == SAFER_HASH_MD5 && size == 16) || (algorithm == SAFER_HASH_SHA256 && size == 32);
    if (!hash || !known)
        return AdvSetStatus(STATUS_INVALID_PARAMETER);
    if (!level || !flags)
        return AdvSetStatus(STATUS_ACCESS_VIOLATION);
    return AdvSetStatus(STATUS_NOT_FOUND);
}

ADVAPI BOOL WINAPI SaferGetLevelInformation(HANDLE handle, DWORD information, PVOID buffer, DWORD size, PDWORD returned)
{
    DWORD value = 0;
    BOOL found = FALSE;
    RtlAcquireSRWLockShared(&g_safer_lock);
    for (SAFER_LEVEL *entry = g_safer_levels; entry; entry = entry->Next) {
        if (entry->Handle == handle) {
            value = information == 2 ? entry->Scope : entry->Level;
            found = TRUE;
            break;
        }
    }
    RtlReleaseSRWLockShared(&g_safer_lock);
    if (!found)
        return AdvSetStatus(STATUS_INVALID_HANDLE);
    /* the level and the scope are the answers there are, the names and descriptions are not kept. */
    if (information != 1 && information != 2) {
        AdvSetError(ERROR_NOT_SUPPORTED);
        return FALSE;
    }
    if (returned)
        *returned = sizeof(DWORD);
    if (!buffer || size < sizeof(DWORD)) {
        AdvSetError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    *(DWORD *)buffer = value;
    return TRUE;
}

ADVAPI BOOL WINAPI SaferSetLevelInformation(
  HANDLE handle, DWORD information, LPCVOID buffer, DWORD size)
{
  if (!buffer || size < sizeof(DWORD)) {
    AdvSetError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  BOOL found = FALSE;
  BOOL valid = (information == 1 || information == 2);
  RtlAcquireSRWLockExclusive(&g_safer_lock);
  for (SAFER_LEVEL *entry = g_safer_levels; entry; entry = entry->Next) {
    if (entry->Handle == handle) {
      found = TRUE;
      if (information == 1) {
        entry->Level = *(const DWORD *)buffer;
      }
      else if (information == 2) {
        entry->Scope = *(const DWORD *)buffer;
      }
      break;
    }
  }
  RtlReleaseSRWLockExclusive(&g_safer_lock);

  if (!found) {
    return AdvSetStatus(STATUS_INVALID_HANDLE);
  }
  if (!valid) {
    AdvSetError(ERROR_NOT_SUPPORTED);
    return FALSE;
  }
  return TRUE;
}

ADVAPI BOOL WINAPI SaferCloseLevel(HANDLE handle)
{
    RtlAcquireSRWLockExclusive(&g_safer_lock);
    SAFER_LEVEL **link = &g_safer_levels;
    while (*link && (*link)->Handle != handle)
        link = &(*link)->Next;
    SAFER_LEVEL *entry = *link;
    if (entry)
        *link = entry->Next;
    RtlReleaseSRWLockExclusive(&g_safer_lock);
    AdvFree(entry);
    return entry ? TRUE : AdvSetStatus(STATUS_INVALID_HANDLE);
}

static NTSTATUS query_token(HANDLE token, ULONG information, PVOID *result)
{
    ULONG size = 0;
    *result = nullptr;
    NTSTATUS status = NtQueryInformationToken(token, information, nullptr, 0, &size);
    while (status == STATUS_BUFFER_TOO_SMALL) {
        PVOID buffer = AdvAlloc(size);
        if (!buffer)
            return STATUS_NO_MEMORY;
        status = NtQueryInformationToken(token, information, buffer, size, &size);
        if (NT_SUCCESS(status)) {
            *result = buffer;
            return status;
        }
        AdvFree(buffer);
    }
    return status;
}

static BOOL nt_authority(const SID *sid)
{
    static const SID_IDENTIFIER_AUTHORITY authority = {{0, 0, 0, 0, 0, 5}};
    return AdvSidValid(sid) && !memcmp(&sid->IdentifierAuthority, &authority, sizeof(authority));
}

static BOOL administrative_sid(const SID *sid)
{
    if (!nt_authority(sid))
        return FALSE;
    if (sid->SubAuthorityCount == 2 && sid->SubAuthority[0] == 32)
        return sid->SubAuthority[1] == 544 || sid->SubAuthority[1] == 547;
    if (sid->SubAuthorityCount == 5 && sid->SubAuthority[0] == 21) {
        ULONG rid = sid->SubAuthority[4];
        return rid == 512 || (rid >= 517 && rid <= 520);
    }
    return FALSE;
}

/* the native exemption descriptor grants system, service, restricted code and write restricted code. */
static BOOL exempt_sid(const SID *sid)
{
    if (!nt_authority(sid) || sid->SubAuthorityCount != 1)
        return FALSE;
    ULONG rid = sid->SubAuthority[0];
    return rid == 18 || rid == 6 || rid == 12 || rid == 33;
}

static BOOL exempt_token(const TOKEN_USER *user, const TOKEN_GROUPS *groups, const TOKEN_GROUPS *restricted)
{
    BOOL allowed = !(user->User.Attributes & SE_GROUP_USE_FOR_DENY_ONLY) && exempt_sid(user->User.Sid);
    for (ULONG i = 0; !allowed && i < groups->GroupCount; i++)
        allowed = (groups->Groups[i].Attributes & (SE_GROUP_ENABLED | SE_GROUP_USE_FOR_DENY_ONLY)) == SE_GROUP_ENABLED &&
                  exempt_sid(groups->Groups[i].Sid);
    if (!allowed || !restricted->GroupCount)
        return allowed;
    for (ULONG i = 0; i < restricted->GroupCount; i++)
        if (exempt_sid(restricted->Groups[i].Sid))
            return TRUE;
    return FALSE;
}

static NTSTATUS duplicate_primary(HANDLE token, PHANDLE result)
{
    struct {
        ULONG Length;
        SECURITY_IMPERSONATION_LEVEL Level;
        BOOLEAN Tracking, EffectiveOnly;
    } qos = {sizeof(qos), SecurityImpersonation, TRUE, FALSE};
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, nullptr, 0, nullptr, nullptr);
    attributes.SecurityQualityOfService = &qos;
    return NtDuplicateToken(token, TOKEN_ALL_ACCESS, &attributes, FALSE, TokenPrimary, result);
}

ADVAPI BOOL WINAPI SaferComputeTokenFromLevel(HANDLE handle, HANDLE input, PHANDLE output, DWORD flags, PVOID reserved)
{
    DWORD level = 0;
    BOOL found = FALSE;
    RtlAcquireSRWLockShared(&g_safer_lock);
    for (SAFER_LEVEL *entry = g_safer_levels; entry; entry = entry->Next) {
        if (entry->Handle == handle) {
            level = entry->Level;
            found = TRUE;
            break;
        }
    }
    RtlReleaseSRWLockShared(&g_safer_lock);
    if (!found)
        return AdvSetStatus(STATUS_INVALID_HANDLE);
    if ((flags & SAFER_COMPARE_ONLY) ? !reserved || !input : !output)
        return AdvSetStatus(STATUS_INVALID_PARAMETER);
    HANDLE token = input, filtered = nullptr, result = nullptr;
    NTSTATUS status = STATUS_SUCCESS;
    if (!token) {
        status = NtOpenThreadToken(NtCurrentThread(), READ_CONTROL | TOKEN_QUERY | TOKEN_DUPLICATE, TRUE, &token);
        if (status == STATUS_NO_TOKEN)
            status = NtOpenProcessToken(NtCurrentProcess(), READ_CONTROL | TOKEN_QUERY | TOKEN_DUPLICATE, &token);
        if (!NT_SUCCESS(status))
            return AdvSetStatus(status);
    }
    TOKEN_USER *user = nullptr;
    TOKEN_GROUPS *groups = nullptr, *restricted = nullptr, *disabled = nullptr;
    TOKEN_PRIVILEGES *privileges = nullptr;
    status = query_token(token, TokenUser, (PVOID *)&user);
    if (NT_SUCCESS(status))
        status = query_token(token, TokenGroups, (PVOID *)&groups);
    if (NT_SUCCESS(status))
        status = query_token(token, TokenRestrictedSids, (PVOID *)&restricted);
    ULONG inert = 0, returned;
    if (NT_SUCCESS(status))
        status = NtQueryInformationToken(token, TokenSandBoxInert, &inert, sizeof(inert), &returned);
    if (!NT_SUCCESS(status))
        goto done;
    BOOL exempt = inert || exempt_token(user, groups, restricted);
    if (level == SAFER_DISALLOWED && !exempt) {
        if (flags & SAFER_COMPARE_ONLY) {
            *(LONG *)reserved = -1;
            goto done;
        }
        status = (NTSTATUS)0xC0000361; /* STATUS_ACCESS_DISABLED_BY_POLICY_DEFAULT. */
        goto done;
    }
    BOOL changed = !exempt && (flags & SAFER_MAKE_INERT);
    BOOL compare_changed = FALSE;
    if (level == SAFER_NORMALUSER && !exempt) {
        SIZE_T capacity = (SIZE_T)groups->GroupCount + 1;
        if (capacity > (~(SIZE_T)0 - FIELD_OFFSET(TOKEN_GROUPS, Groups)) / sizeof(SID_AND_ATTRIBUTES)) {
            status = STATUS_NO_MEMORY;
            goto done;
        }
        disabled = AdvAlloc(FIELD_OFFSET(TOKEN_GROUPS, Groups) + capacity * sizeof(SID_AND_ATTRIBUTES));
        if (!disabled) {
            status = STATUS_NO_MEMORY;
            goto done;
        }
        disabled->GroupCount = 0;
        for (SIZE_T i = 0; i < capacity; i++) {
            SID_AND_ATTRIBUTES group = i ? groups->Groups[i - 1] : user->User;
            if (!administrative_sid(group.Sid) || (group.Attributes & SE_GROUP_USE_FOR_DENY_ONLY))
                continue;
            changed = TRUE;
            compare_changed |= (group.Attributes & SE_GROUP_ENABLED) != 0;
            disabled->Groups[disabled->GroupCount++] = group;
        }
        if (!(flags & SAFER_COMPARE_ONLY)) {
            status = query_token(token, TokenPrivileges, (PVOID *)&privileges);
            if (!NT_SUCCESS(status))
                goto done;
            for (ULONG i = 0; i < privileges->PrivilegeCount; i++)
                if (privileges->Privileges[i].Luid.HighPart || privileges->Privileges[i].Luid.LowPart != 23)
                    changed = TRUE;
        }
    }
    if (flags & SAFER_COMPARE_ONLY) {
        *(LONG *)reserved = compare_changed ? -1 : 1;
        goto done;
    }
    if ((flags & SAFER_NULL_IF_EQUAL) && !changed) {
        *output = nullptr;
        goto success;
    }
    if (!exempt && (level == SAFER_NORMALUSER || (flags & SAFER_MAKE_INERT))) {
        ULONG filter_flags = (level == SAFER_NORMALUSER ? 1 : 0) | ((flags & SAFER_MAKE_INERT) ? 2 : 0);
        for (ULONG i = 0; i < restricted->GroupCount; i++)
            restricted->Groups[i].Attributes = 0;
        status = NtFilterToken(token, filter_flags, disabled, nullptr, restricted, &filtered);
        if (!NT_SUCCESS(status))
            goto done;
    }
    status = duplicate_primary(filtered ? filtered : token, &result);
    if (!NT_SUCCESS(status))
        goto done;
    if (filtered && level == SAFER_NORMALUSER) {
        status = NtSetInformationToken(result, TokenOwner, &user->User.Sid, sizeof(PSID));
        if (!NT_SUCCESS(status)) {
            NtClose(result);
            goto done;
        }
    }
    *output = result;
success:
    if ((flags & SAFER_WANT_FLAGS) && reserved)
        *(DWORD *)reserved = flags & SAFER_MAKE_INERT ? 0x20000 : 0;
done:
    AdvFree(privileges);
    AdvFree(disabled);
    AdvFree(restricted);
    AdvFree(groups);
    AdvFree(user);
    if (filtered)
        NtClose(filtered);
    if (!input)
        NtClose(token);
    return NT_SUCCESS(status) ? TRUE : AdvSetStatus(status);
}

typedef struct SAFER_POLICY_STATE {
  DWORD DefaultLevel;
  DWORD TransparentEnabled;
  DWORD EvalUserScope;
  DWORD ScopeFlags;
  DWORD DefaultFlags;
  DWORD AuthenticodeEnabled;
} SAFER_POLICY_STATE;

static SAFER_POLICY_STATE g_safer_policy[2] = {
  {SAFER_FULLYTRUSTED, 1, 1, 0, 0, 0},
  {SAFER_FULLYTRUSTED, 1, 1, 0, 0, 0},
};

static HKEY g_safer_reg_scope = nullptr;
static LONG g_safer_event_count = 0;

typedef struct SAFER_HOOK_TABLE {
  DWORD Version;
  PVOID Callback;
} SAFER_HOOK_TABLE;

static const SAFER_HOOK_TABLE g_safer_default_hook = {2, nullptr};
static const SAFER_HOOK_TABLE *g_safer_active_hook = &g_safer_default_hook;

ADVAPI BOOL WINAPI CreateCodeAuthzLevel(
  DWORD scope, DWORD level, DWORD flags, PHANDLE result, PVOID reserved)
{
  return SaferCreateLevel(scope, level, flags, result, reserved);
}

ADVAPI BOOL WINAPI CloseCodeAuthzLevel(HANDLE handle)
{
  return SaferCloseLevel(handle);
}

ADVAPI BOOL WINAPI ComputeAccessTokenFromCodeAuthzLevel(
  HANDLE handle, HANDLE input, PHANDLE output, DWORD flags, PVOID reserved)
{
  return SaferComputeTokenFromLevel(handle, input, output, flags, reserved);
}

ADVAPI BOOL WINAPI IdentifyCodeAuthzLevelW(
  DWORD count, PVOID records, PHANDLE result, PVOID reserved)
{
  return SaferIdentifyLevel(count, records, result, reserved);
}

ADVAPI BOOL WINAPI GetInformationCodeAuthzLevelW(
  HANDLE handle, DWORD information, PVOID buffer, DWORD size, PDWORD returned)
{
  return SaferGetLevelInformation(handle, information, buffer, size, returned);
}

ADVAPI BOOL WINAPI SetInformationCodeAuthzLevelW(
  HANDLE handle, DWORD information, LPCVOID buffer, DWORD size)
{
  return SaferSetLevelInformation(handle, information, buffer, size);
}

ADVAPI BOOL WINAPI SaferGetPolicyInformation(
  DWORD scope, DWORD info_class, DWORD size, PVOID buffer, PDWORD ret_size,
  PVOID reserved)
{
  if (reserved) {
    AdvSetError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (scope != 1 && scope != 2) {
    AdvSetError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (!ret_size && !buffer) {
    AdvSetError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  DWORD idx = scope - 1;
  if (info_class == 1) {
    static const DWORD levels[3] = {
      SAFER_DISALLOWED, SAFER_NORMALUSER, SAFER_FULLYTRUSTED
    };
    if (ret_size) {
      *ret_size = sizeof(levels);
    }
    if (!buffer || size < sizeof(levels)) {
      AdvSetError(ERROR_INSUFFICIENT_BUFFER);
      return FALSE;
    }
    memcpy(buffer, levels, sizeof(levels));
    return TRUE;
  }

  DWORD value = 0;
  BOOL supported = TRUE;
  RtlAcquireSRWLockShared(&g_safer_lock);
  switch (info_class) {
    case 2:
      value = g_safer_policy[idx].TransparentEnabled;
      break;
    case 3:
      value = g_safer_policy[idx].DefaultLevel;
      break;
    case 4:
      value = g_safer_policy[idx].EvalUserScope;
      break;
    case 5:
      value = g_safer_policy[idx].ScopeFlags;
      break;
    case 6:
      value = g_safer_policy[idx].DefaultFlags;
      break;
    case 7:
      value = g_safer_policy[idx].AuthenticodeEnabled;
      break;
    default:
      supported = FALSE;
      break;
  }
  RtlReleaseSRWLockShared(&g_safer_lock);

  if (!supported) {
    AdvSetError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (ret_size) {
    *ret_size = sizeof(DWORD);
  }
  if (!buffer || size < sizeof(DWORD)) {
    AdvSetError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  *(DWORD *)buffer = value;
  return TRUE;
}

ADVAPI BOOL WINAPI SaferSetPolicyInformation(
  DWORD scope, DWORD info_class, DWORD size, PVOID buffer, PVOID reserved)
{
  if (reserved || (scope != 1 && scope != 2) || !buffer ||
      size < sizeof(DWORD)) {
    AdvSetError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  DWORD value = *(const DWORD *)buffer;
  DWORD idx = scope - 1;
  BOOL ok = TRUE;
  RtlAcquireSRWLockExclusive(&g_safer_lock);
  switch (info_class) {
    case 2:
      g_safer_policy[idx].TransparentEnabled = value ? 1 : 0;
      break;
    case 3:
      if (value != SAFER_DISALLOWED && value != SAFER_NORMALUSER &&
          value != SAFER_FULLYTRUSTED) {
        ok = FALSE;
      }
      else {
        g_safer_policy[idx].DefaultLevel = value;
      }
      break;
    case 4:
      g_safer_policy[idx].EvalUserScope = value ? 1 : 0;
      break;
    case 5:
      g_safer_policy[idx].ScopeFlags = value;
      break;
    case 6:
      g_safer_policy[idx].DefaultFlags = value;
      break;
    case 7:
      g_safer_policy[idx].AuthenticodeEnabled = value ? 1 : 0;
      break;
    default:
      ok = FALSE;
      break;
  }
  RtlReleaseSRWLockExclusive(&g_safer_lock);

  if (!ok) {
    AdvSetError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  return TRUE;
}

ADVAPI BOOL WINAPI GetInformationCodeAuthzPolicyW(
  DWORD scope, DWORD info_class, DWORD size, PVOID buffer, PDWORD ret_size,
  PVOID reserved)
{
  return SaferGetPolicyInformation(
    scope, info_class, size, buffer, ret_size, reserved);
}

ADVAPI BOOL WINAPI SetInformationCodeAuthzPolicyW(
  DWORD scope, DWORD info_class, DWORD size, PVOID buffer, PVOID reserved)
{
  return SaferSetPolicyInformation(scope, info_class, size, buffer, reserved);
}

ADVAPI BOOL WINAPI SaferRecordEventLogEntry(
  HANDLE handle, LPCWSTR target_path, PVOID reserved)
{
  if (!target_path || reserved) {
    AdvSetError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  BOOL found = FALSE;
  RtlAcquireSRWLockShared(&g_safer_lock);
  for (SAFER_LEVEL *entry = g_safer_levels; entry; entry = entry->Next) {
    if (entry->Handle == handle) {
      found = TRUE;
      break;
    }
  }
  RtlReleaseSRWLockShared(&g_safer_lock);
  if (!found) {
    return AdvSetStatus(STATUS_INVALID_HANDLE);
  }
  InterlockedIncrement(&g_safer_event_count);
  return TRUE;
}

ADVAPI BOOL WINAPI SaferiRecordEventLogEntry(
  HANDLE handle, LPCWSTR target_path, PVOID reserved)
{
  return SaferRecordEventLogEntry(handle, target_path, reserved);
}

ADVAPI BOOL WINAPI SaferiChangeRegistryScope(HKEY root_key, DWORD flags)
{
  if (flags > 1) {
    AdvSetError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  RtlAcquireSRWLockExclusive(&g_safer_lock);
  g_safer_reg_scope = root_key;
  RtlReleaseSRWLockExclusive(&g_safer_lock);
  return TRUE;
}

static NTSTATUS token_trust_rank(HANDLE token, DWORD *rank)
{
  TOKEN_USER *user = nullptr;
  TOKEN_GROUPS *groups = nullptr;
  NTSTATUS status = query_token(token, TokenUser, (PVOID *)&user);
  if (NT_SUCCESS(status)) {
    status = query_token(token, TokenGroups, (PVOID *)&groups);
  }
  if (!NT_SUCCESS(status)) {
    AdvFree(user);
    AdvFree(groups);
    return status;
  }
  DWORD level = SAFER_NORMALUSER;
  if (administrative_sid(user->User.Sid)) {
    level = SAFER_FULLYTRUSTED;
  }
  else {
    for (ULONG i = 0; i < groups->GroupCount; i++) {
      if ((groups->Groups[i].Attributes & SE_GROUP_ENABLED) &&
          !(groups->Groups[i].Attributes & SE_GROUP_USE_FOR_DENY_ONLY) &&
          administrative_sid(groups->Groups[i].Sid)) {
        level = SAFER_FULLYTRUSTED;
        break;
      }
    }
  }
  AdvFree(user);
  AdvFree(groups);
  *rank = level;
  return STATUS_SUCCESS;
}

ADVAPI BOOL WINAPI SaferiCompareTokenLevels(
  HANDLE token1, HANDLE token2, PDWORD result)
{
  if (!token1 || !token2 || !result) {
    AdvSetError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  DWORD r1 = 0, r2 = 0;
  NTSTATUS status = token_trust_rank(token1, &r1);
  if (NT_SUCCESS(status)) {
    status = token_trust_rank(token2, &r2);
  }
  if (!NT_SUCCESS(status)) {
    return AdvSetStatus(status);
  }
  if (r1 < r2) {
    *result = (DWORD)-1;
  }
  else if (r1 > r2) {
    *result = 1;
  }
  else {
    *result = 0;
  }
  return TRUE;
}

ADVAPI NTSTATUS WINAPI SaferiIsDllAllowed(
  HANDLE file_handle, PUNICODE_STRING file_name)
{
  (void)file_handle;
  if (file_name && file_name->Length && !file_name->Buffer) {
    return STATUS_INVALID_PARAMETER;
  }
  RtlAcquireSRWLockShared(&g_safer_lock);
  DWORD def_level = g_safer_policy[0].DefaultLevel;
  RtlReleaseSRWLockShared(&g_safer_lock);
  if (def_level == SAFER_DISALLOWED) {
    return (NTSTATUS)0xC0000361;
  }
  return STATUS_SUCCESS;
}

ADVAPI BOOL WINAPI SaferiIsExecutableFileType(
  LPCWSTR full_pathname, BOOLEAN from_shell_execute)
{
  if (!full_pathname || !*full_pathname) {
    return FALSE;
  }

  LPCWSTR dot = nullptr;
  for (LPCWSTR p = full_pathname; *p; p++) {
    if (*p == L'\\' || *p == L'/') {
      dot = nullptr;
    }
    else if (*p == L'.') {
      dot = p;
    }
  }
  if (!dot || !dot[1]) {
    return FALSE;
  }

  static const LPCWSTR exts[] = {
    L"ADE", L"ADP", L"BAS", L"BAT", L"CHM", L"CMD", L"COM", L"CPL",
    L"CRT", L"EXE", L"HLP", L"HTA", L"INF", L"INS", L"ISP", L"MDB",
    L"MDE", L"MSC", L"MSI", L"MSP", L"MST", L"OCX", L"PCD", L"PIF",
    L"REG", L"SCR", L"SHS", L"VB",  L"WSC",
  };
  LPCWSTR ext = dot + 1;
  for (SIZE_T i = 0; i < RTL_NUMBER_OF(exts); i++) {
    if (!_wcsicmp(ext, exts[i])) {
      return TRUE;
    }
  }
  if (from_shell_execute &&
      (!_wcsicmp(ext, L"LNK") || !_wcsicmp(ext, L"URL"))) {
    return TRUE;
  }
  return FALSE;
}

ADVAPI BOOL WINAPI SaferiPopulateDefaultsInRegistry(
  HKEY base_key, LPCWSTR server_name)
{
  if (!base_key) {
    AdvSetError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (server_name && *server_name && !AdvIsLocalSystem(server_name)) {
    AdvSetError(ERROR_BAD_NETPATH);
    return FALSE;
  }

  HKEY root = base_key;
  RtlAcquireSRWLockShared(&g_safer_lock);
  if (!root && g_safer_reg_scope) {
    root = g_safer_reg_scope;
  }
  RtlReleaseSRWLockShared(&g_safer_lock);

  HKEY key = nullptr;
  LSTATUS st = RegCreateKeyExW(
    root, L"CodeIdentifiers", 0, nullptr, 0, KEY_SET_VALUE, nullptr,
    &key, nullptr);
  if (st != ERROR_SUCCESS) {
    AdvSetError((DWORD)st);
    return FALSE;
  }

  DWORD def_level = SAFER_FULLYTRUSTED;
  DWORD transparent = 1;
  DWORD policy_scope = 0;
  RegSetValueExW(
    key, L"DefaultLevel", 0, REG_DWORD, (const BYTE *)&def_level,
    sizeof(def_level));
  RegSetValueExW(
    key, L"TransparentEnabled", 0, REG_DWORD, (const BYTE *)&transparent,
    sizeof(transparent));
  RegSetValueExW(
    key, L"PolicyScope", 0, REG_DWORD, (const BYTE *)&policy_scope,
    sizeof(policy_scope));
  RegCloseKey(key);
  return TRUE;
}

ADVAPI DWORD WINAPI SaferiRegisterHook(
  const SAFER_HOOK_TABLE *table, BOOL install)
{
  if (!table || table->Version != 2 || !table->Callback) {
    return ERROR_INVALID_PARAMETER;
  }
  DWORD err = ERROR_SUCCESS;
  RtlAcquireSRWLockExclusive(&g_safer_lock);
  if (install) {
    if (g_safer_active_hook != &g_safer_default_hook) {
      err = ERROR_INVALID_PARAMETER;
    }
    else {
      g_safer_active_hook = table;
    }
  }
  else {
    if (g_safer_active_hook != table) {
      err = ERROR_INVALID_PARAMETER;
    }
    else {
      g_safer_active_hook = &g_safer_default_hook;
    }
  }
  RtlReleaseSRWLockExclusive(&g_safer_lock);
  return err;
}
