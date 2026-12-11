/* Win32 KTM entry points over the native transaction system services. */
#include <mime/ktm.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>

static BOOL result(NTSTATUS status)
{
    if (status == STATUS_SUCCESS)
        return TRUE;
    SetLastError(status == STATUS_PENDING ? ERROR_IO_PENDING :
                 status == STATUS_TIMEOUT ? WAIT_TIMEOUT : RtlNtStatusToDosError(status));
    return FALSE;
}

static HANDLE opened(NTSTATUS status, HANDLE handle)
{
    if (NT_SUCCESS(status))
        return handle;
    result(status);
    return INVALID_HANDLE_VALUE;
}

static void attributes(POBJECT_ATTRIBUTES object, LPSECURITY_ATTRIBUTES security)
{
    InitializeObjectAttributes(object, nullptr, security && security->bInheritHandle ? OBJ_INHERIT : 0,
                               nullptr, security ? security->lpSecurityDescriptor : nullptr);
}

static LARGE_INTEGER relative_timeout(DWORD milliseconds)
{
    return (LARGE_INTEGER){.QuadPart = -(LONGLONG)milliseconds * 10000};
}

HANDLE WINAPI CreateTransactionManager(LPSECURITY_ATTRIBUTES security, PCWSTR path, DWORD options, DWORD strength)
{
    UNICODE_STRING name = {};
    NTSTATUS status = path ? RtlDosPathNameToNtPathName_U_WithStatus(path, &name, nullptr, nullptr) : STATUS_SUCCESS;
    HANDLE handle = nullptr;
    if (NT_SUCCESS(status)) {
        OBJECT_ATTRIBUTES object;
        attributes(&object, security);
        status = NtCreateTransactionManager(&handle, GENERIC_ALL, &object, path ? &name : nullptr, options, strength);
        if (path)
            RtlFreeUnicodeString(&name);
    }
    return opened(status, handle);
}

HANDLE WINAPI OpenTransactionManager(PCWSTR path, ACCESS_MASK access, DWORD options)
{
    UNICODE_STRING name;
    NTSTATUS status = RtlDosPathNameToNtPathName_U_WithStatus(path, &name, nullptr, nullptr);
    HANDLE handle = nullptr;
    if (NT_SUCCESS(status)) {
        status = NtOpenTransactionManager(&handle, access, nullptr, &name, nullptr, options);
        RtlFreeUnicodeString(&name);
    }
    return opened(status, handle);
}

HANDLE WINAPI OpenTransactionManagerById(GUID *id, ACCESS_MASK access, DWORD options)
{
    HANDLE handle = nullptr;
    NTSTATUS status = NtOpenTransactionManager(&handle, access, nullptr, nullptr, id, options);
    return opened(status, handle);
}

BOOL WINAPI RenameTransactionManager(PCWSTR path, GUID *id)
{
    UNICODE_STRING name;
    NTSTATUS status = RtlDosPathNameToNtPathName_U_WithStatus(path, &name, nullptr, nullptr);
    if (NT_SUCCESS(status)) {
        status = NtRenameTransactionManager(&name, id);
        RtlFreeUnicodeString(&name);
    }
    return result(status);
}

HANDLE WINAPI CreateTransaction(LPSECURITY_ATTRIBUTES security, GUID *id, DWORD options, DWORD isolation_level,
                                DWORD isolation_flags, DWORD milliseconds, PCWSTR description)
{
    OBJECT_ATTRIBUTES object;
    attributes(&object, security);
    UNICODE_STRING text;
    NTSTATUS status = RtlInitUnicodeStringEx(&text, description);
    HANDLE handle = nullptr;
    if (NT_SUCCESS(status)) {
        LARGE_INTEGER timeout = relative_timeout(milliseconds);
        status = NtCreateTransaction(&handle, GENERIC_ALL, &object, id, nullptr, options, isolation_level,
                                     isolation_flags, milliseconds && milliseconds != INFINITE ? &timeout : nullptr,
                                     description ? &text : nullptr);
    }
    return opened(status, handle);
}

HANDLE WINAPI OpenTransaction(ACCESS_MASK access, GUID *id)
{
    HANDLE handle = nullptr;
    NTSTATUS status = NtOpenTransaction(&handle, access, nullptr, id, nullptr);
    return opened(status, handle);
}

HANDLE WINAPI CreateResourceManager(LPSECURITY_ATTRIBUTES security, GUID *id, DWORD options, HANDLE manager,
                                    PCWSTR description)
{
    OBJECT_ATTRIBUTES object;
    attributes(&object, security);
    UNICODE_STRING text;
    NTSTATUS status = RtlInitUnicodeStringEx(&text, description);
    HANDLE handle = nullptr;
    if (NT_SUCCESS(status))
        status = NtCreateResourceManager(&handle, GENERIC_ALL, manager, id, &object, options, description ? &text : nullptr);
    return opened(status, handle);
}

HANDLE WINAPI OpenResourceManager(ACCESS_MASK access, HANDLE manager, GUID *id)
{
    HANDLE handle = nullptr;
    NTSTATUS status = NtOpenResourceManager(&handle, access, manager, id, nullptr);
    return opened(status, handle);
}

HANDLE WINAPI CreateEnlistment(LPSECURITY_ATTRIBUTES security, HANDLE resource, HANDLE transaction, DWORD mask,
                               DWORD options, PVOID key)
{
    OBJECT_ATTRIBUTES object;
    attributes(&object, security);
    HANDLE handle = nullptr;
    NTSTATUS status = NtCreateEnlistment(&handle, GENERIC_ALL, resource, transaction, &object, options, mask, key);
    return opened(status, handle);
}

HANDLE WINAPI OpenEnlistment(ACCESS_MASK access, HANDLE resource, GUID *id)
{
    HANDLE handle = nullptr;
    NTSTATUS status = NtOpenEnlistment(&handle, access, resource, id, nullptr);
    return opened(status, handle);
}

#define CLOCK_OPERATION(name) \
    BOOL WINAPI name(HANDLE handle, PLARGE_INTEGER clock) { return result(Nt##name(handle, clock)); }
CLOCK_OPERATION(CommitComplete)
CLOCK_OPERATION(CommitEnlistment)
CLOCK_OPERATION(PrePrepareComplete)
CLOCK_OPERATION(PrePrepareEnlistment)
CLOCK_OPERATION(PrepareComplete)
CLOCK_OPERATION(PrepareEnlistment)
CLOCK_OPERATION(ReadOnlyEnlistment)
CLOCK_OPERATION(RollbackComplete)
CLOCK_OPERATION(RollbackEnlistment)
CLOCK_OPERATION(RollforwardTransactionManager)
CLOCK_OPERATION(SinglePhaseReject)
#undef CLOCK_OPERATION

BOOL WINAPI CommitTransaction(HANDLE handle) { return result(NtCommitTransaction(handle, TRUE)); }
BOOL WINAPI CommitTransactionAsync(HANDLE handle)
{
    NTSTATUS status = NtCommitTransaction(handle, FALSE);
    return status == STATUS_PENDING || result(status);
}
BOOL WINAPI RollbackTransaction(HANDLE handle) { return result(NtRollbackTransaction(handle, TRUE)); }
BOOL WINAPI RollbackTransactionAsync(HANDLE handle)
{
    NTSTATUS status = NtRollbackTransaction(handle, FALSE);
    return status == STATUS_PENDING || result(status);
}
BOOL WINAPI RecoverTransactionManager(HANDLE handle) { return result(NtRecoverTransactionManager(handle)); }
BOOL WINAPI RecoverResourceManager(HANDLE handle) { return result(NtRecoverResourceManager(handle)); }
BOOL WINAPI RecoverEnlistment(HANDLE handle, PVOID key) { return result(NtRecoverEnlistment(handle, key)); }

BOOL WINAPI GetNotificationResourceManager(HANDLE handle, PVOID notice, ULONG length, DWORD milliseconds, PULONG written)
{
    LARGE_INTEGER timeout = relative_timeout(milliseconds);
    return result(NtGetNotificationResourceManager(handle, notice, length, milliseconds == INFINITE ? nullptr : &timeout,
                                                   written, 0, 0));
}

BOOL WINAPI GetNotificationResourceManagerAsync(HANDLE handle, PVOID notice, ULONG length, PULONG written,
                                                LPOVERLAPPED overlapped)
{
    return result(NtGetNotificationResourceManager(handle, notice, length, nullptr, written, 1, (ULONG_PTR)overlapped));
}

BOOL WINAPI SetResourceManagerCompletionPort(HANDLE handle, HANDLE port, ULONG_PTR key)
{
    struct { HANDLE Port; ULONG_PTR Key; } binding = {port, key};
    return result(NtSetInformationResourceManager(handle, 1, &binding, sizeof(binding)));
}

BOOL WINAPI GetEnlistmentRecoveryInformation(HANDLE handle, ULONG length, PVOID buffer, PULONG written)
{
    return result(NtQueryInformationEnlistment(handle, 1, buffer, length, written));
}

BOOL WINAPI SetEnlistmentRecoveryInformation(HANDLE handle, ULONG length, PVOID buffer)
{
    return result(NtSetInformationEnlistment(handle, 1, buffer, length));
}

static BOOL get_manager_basic(HANDLE handle, GUID *id, PLARGE_INTEGER clock)
{
    struct { GUID Id; LARGE_INTEGER Clock; } basic;
    NTSTATUS status = NtQueryInformationTransactionManager(handle, 0, &basic, sizeof(basic), nullptr);
    if (NT_SUCCESS(status)) {
        if (id)
            *id = basic.Id;
        if (clock)
            *clock = basic.Clock;
    }
    return result(status);
}

BOOL WINAPI GetCurrentClockTransactionManager(HANDLE handle, PLARGE_INTEGER clock)
{
    return clock ? get_manager_basic(handle, nullptr, clock) : result(STATUS_INVALID_PARAMETER);
}

BOOL WINAPI GetTransactionManagerId(HANDLE handle, GUID *id)
{
    return id ? get_manager_basic(handle, id, nullptr) : result(STATUS_INVALID_PARAMETER);
}

BOOL WINAPI GetTransactionId(HANDLE handle, GUID *id)
{
    if (!id)
        return result(STATUS_INVALID_PARAMETER);
    struct { GUID Id; ULONG State, Outcome; } basic;
    NTSTATUS status = NtQueryInformationTransaction(handle, 0, &basic, sizeof(basic), nullptr);
    if (NT_SUCCESS(status))
        *id = basic.Id;
    return result(status);
}

BOOL WINAPI GetEnlistmentId(HANDLE handle, GUID *id)
{
    if (!id)
        return result(STATUS_INVALID_PARAMETER);
    GUID basic[3];
    NTSTATUS status = NtQueryInformationEnlistment(handle, 0, basic, sizeof(basic), nullptr);
    if (NT_SUCCESS(status))
        *id = basic[0];
    return result(status);
}

typedef struct {
    ULONG IsolationLevel, IsolationFlags;
    LARGE_INTEGER Timeout;
    ULONG Outcome, DescriptionLength;
    WCHAR Description[64];
} TRANSACTION_PROPERTIES;

BOOL WINAPI GetTransactionInformation(HANDLE handle, PDWORD outcome, PDWORD isolation_level, PDWORD isolation_flags,
                                      PDWORD milliseconds, DWORD characters, PWSTR description)
{
    TRANSACTION_PROPERTIES properties;
    NTSTATUS status = NtQueryInformationTransaction(handle, 1, &properties, sizeof(properties), nullptr);
    if (!NT_SUCCESS(status))
        return result(status);
    ULONG text = properties.DescriptionLength / sizeof(WCHAR);
    if (description && characters <= text)
        return result(STATUS_BUFFER_TOO_SMALL);
    if (outcome)
        *outcome = properties.Outcome;
    if (isolation_level)
        *isolation_level = properties.IsolationLevel;
    if (isolation_flags)
        *isolation_flags = properties.IsolationFlags;
    if (milliseconds) {
        LONGLONG timeout = properties.Timeout.QuadPart;
        *milliseconds = timeout < 0 ? (DWORD)(-(timeout / 10000)) : 0;
    }
    if (description) {
        memcpy(description, properties.Description, properties.DescriptionLength);
        description[text] = 0;
    }
    return TRUE;
}

BOOL WINAPI SetTransactionInformation(HANDLE handle, DWORD isolation_level, DWORD isolation_flags, DWORD milliseconds,
                                      PCWSTR description)
{
    TRANSACTION_PROPERTIES properties = {
        .IsolationLevel = isolation_level, .IsolationFlags = isolation_flags,
        .Timeout = relative_timeout(milliseconds),
    };
    UNICODE_STRING text;
    NTSTATUS status = RtlInitUnicodeStringEx(&text, description);
    if (!NT_SUCCESS(status))
        return result(status);
    if (text.Length > sizeof(properties.Description))
        return result(STATUS_INVALID_PARAMETER);
    properties.DescriptionLength = text.Length;
    if (text.Length)
        memcpy(properties.Description, text.Buffer, text.Length);
    return result(NtSetInformationTransaction(handle, 1, &properties, sizeof(properties)));
}
