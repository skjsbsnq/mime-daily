#pragma once

#include <mime/nt.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>

#define TOKEN_DUPLICATE_ 0x0002u
#define TOKEN_QUERY_ 0x0008u
#define TOKEN_ALL_ACCESS_ 0xF01FFu
#define TOKEN_USER_CLASS 1u
#define TOKEN_PRIVILEGES_CLASS 3u
#define TOKEN_ELEVATION_TYPE_CLASS 18u
#define TOKEN_LINKED_TOKEN_CLASS 19u
#define TOKEN_INTEGRITY_LEVEL_CLASS 25u
#define TOKEN_IS_APP_CONTAINER_CLASS 29u
#define SECURITY_MANDATORY_MEDIUM_RID_ 0x2000u
#define SE_TCB_PRIVILEGE 7u

NTSYSCALLAPI NTSTATUS NTAPI NtDuplicateToken(
  HANDLE token, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
  BOOLEAN effective_only, ULONG type, PHANDLE new_token);

static ULONG service_rid(HANDLE token)
{
  union {
    struct {
      PSID Sid;
      ULONG Attributes;
    } User;
    UCHAR Raw[128];
  } info;
  ULONG got;
  if (!NT_SUCCESS(NtQueryInformationToken(
        token, TOKEN_USER_CLASS, &info, sizeof(info), &got))) {
    return ~0u;
  }
  const UCHAR *sid = info.User.Sid;
  static const UCHAR nt[6] = {0, 0, 0, 0, 0, 5};
  if (sid[1] == 1 && !memcmp(sid + 2, nt, 6)) {
    ULONG rid = *(const ULONG *)(sid + 8);
    if (rid == 18 || rid == 19 || rid == 20) {
      return rid;
    }
  }
  return 0;
}

static BOOL is_session_user_token(HANDLE token)
{
  union {
    struct {
      PSID Sid;
      ULONG Attributes;
    } Entry;
    UCHAR Raw[128];
  } info;
  ULONG got = 0;

  if (!NT_SUCCESS(NtQueryInformationToken(
        token, TOKEN_USER_CLASS, &info, sizeof(info), &got)) ||
      got < sizeof(info.Entry) || !info.Entry.Sid) {
    return FALSE;
  }

  const UCHAR *sid = info.Entry.Sid;
  static const UCHAR nt[6] = {0, 0, 0, 0, 0, 5};
  if (sid[0] != 1 || sid[1] < 5 || memcmp(sid + 2, nt, 6)) {
    return FALSE;
  }

  ULONG authority = 0;
  memcpy(&authority, sid + 8, sizeof(authority));
  if (authority != 21u) {
    return FALSE;
  }

  ULONG app_container = 0;
  if (NT_SUCCESS(NtQueryInformationToken(
        token, TOKEN_IS_APP_CONTAINER_CLASS, &app_container,
        sizeof(app_container), &got)) &&
      app_container) {
    return FALSE;
  }

  if (NT_SUCCESS(NtQueryInformationToken(
        token, TOKEN_INTEGRITY_LEVEL_CLASS, &info, sizeof(info), &got)) &&
      got >= sizeof(info.Entry) && info.Entry.Sid) {
    const UCHAR *label = info.Entry.Sid;
    if (label[0] == 1 && label[1] >= 1) {
      ULONG rid = 0;
      memcpy(&rid, label + 8 + (label[1] - 1u) * sizeof(ULONG), sizeof(rid));
      if (rid < SECURITY_MANDATORY_MEDIUM_RID_) {
        return FALSE;
      }
    }
  }

  return TRUE;
}

static BOOL caller_is_tcb(void)
{
  HANDLE token;
  if (!NT_SUCCESS(NtOpenThreadToken(
        NtCurrentThread(), TOKEN_QUERY_, TRUE, &token)) &&
      !NT_SUCCESS(NtOpenProcessToken(
        NtCurrentProcess(), TOKEN_QUERY_, &token))) {
    return FALSE;
  }
  BOOL ok = service_rid(token) == 18;
  union {
    struct {
      ULONG Count;
      struct {
        LUID Luid;
        ULONG Attributes;
      } Privileges[1];
    } Set;
    UCHAR Raw[1024];
  } info;
  ULONG got, held = FALSE;
  if (ok && NT_SUCCESS(NtQueryInformationToken(
              token, TOKEN_PRIVILEGES_CLASS, &info, sizeof(info), &got))) {
    for (ULONG i = 0; i < info.Set.Count; i++) {
      held |= info.Set.Privileges[i].Luid.LowPart == SE_TCB_PRIVILEGE &&
              !info.Set.Privileges[i].Luid.HighPart;
    }
  }
  NtClose(token);
  return ok && held;
}

static HANDLE session_logon_token(ULONG session)
{
  ULONG size = 0x10000, got;
  UCHAR *buffer = nullptr;
  NTSTATUS status;
  do {
    LocalFree(buffer);
    size *= 2;
    buffer = LocalAlloc(LMEM_FIXED, size);
    status = buffer
      ? NtQuerySystemInformation(SystemProcessInformation, buffer, size, &got)
      : STATUS_NO_MEMORY;
  } while (status == STATUS_INFO_LENGTH_MISMATCH && size < 0x1000000);

  HANDLE found = nullptr;
  for (ULONG offset = 0; NT_SUCCESS(status) && !found;) {
    SYSTEM_PROCESS_INFORMATION *p =
      (SYSTEM_PROCESS_INFORMATION *)(buffer + offset);
    HANDLE process, token;
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, nullptr, 0, nullptr, nullptr);
    CLIENT_ID cid = {p->UniqueProcessId, nullptr};
    if (p->SessionId == session && p->UniqueProcessId &&
        NT_SUCCESS(NtOpenProcess(
          &process, PROCESS_QUERY_LIMITED_INFORMATION, &oa, &cid))) {
      if (NT_SUCCESS(NtOpenProcessToken(
            process, TOKEN_DUPLICATE_ | TOKEN_QUERY_, &token))) {
        ULONG type = 0;
        if (is_session_user_token(token) &&
            NT_SUCCESS(NtQueryInformationToken(
              token, TOKEN_ELEVATION_TYPE_CLASS, &type, sizeof(type), &got))) {
          HANDLE logon = token;
          if (type == 2 &&
              !NT_SUCCESS(NtQueryInformationToken(
                token, TOKEN_LINKED_TOKEN_CLASS, &logon, sizeof(logon),
                &got))) {
            logon = nullptr;
          }
          if (logon && !NT_SUCCESS(NtDuplicateToken(
                         logon, TOKEN_ALL_ACCESS_, &oa, FALSE, 1, &found))) {
            found = nullptr;
          }
          if (logon && logon != token) {
            NtClose(logon);
          }
        }
        NtClose(token);
      }
      NtClose(process);
    }
    if (!p->NextEntryOffset) {
      break;
    }
    offset += p->NextEntryOffset;
  }
  LocalFree(buffer);
  return found;
}
