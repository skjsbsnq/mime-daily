/* The KTM object and access checks stay in the native services. */
#define MIME_NTDLL
#define NTSYSCALLAPI
#include <mime/ktm.h>
#include <mime/ntrtl.h>
#include <mime/ntrtlsec.h>
#include "mime_svc_nt.h"
#include "wow32_convert.h"

static BOOLEAN within32(ULONG_PTR address, SIZE_T size)
{
    ULONG64 limit = Mx32AddressLimit();
    return !size || (address < limit && size <= limit - address);
}

static NTSTATUS capture_string(ULONG address, UNICODE_STRING *string)
{
    if (!address)
        return STATUS_SUCCESS;
    if (!within32(address, sizeof(MIME_STRING32)))
        return STATUS_ACCESS_VIOLATION;
    *string = string32(address);
    return within32((ULONG_PTR)string->Buffer, string->Length) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

static NTSTATUS capture_attributes(ULONG address, OBJECT_ATTRIBUTES *object, UNICODE_STRING *name)
{
    if (!address)
        return STATUS_SUCCESS;
    if (!within32(address, sizeof(MIME_OBJECT_ATTRIBUTES32)))
        return STATUS_ACCESS_VIOLATION;
    MIME_OBJECT_ATTRIBUTES32 in;
    memcpy(&in, pointer32(address), sizeof(in));
    if (in.Length != sizeof(in))
        return STATUS_INVALID_PARAMETER;
    if ((in.SecurityDescriptor && !within32(in.SecurityDescriptor, sizeof(SECURITY_DESCRIPTOR_RELATIVE))) ||
        (in.SecurityQualityOfService && !within32(in.SecurityQualityOfService, 12)))
        return STATUS_ACCESS_VIOLATION;

    NTSTATUS status = capture_string(in.ObjectName, name);
    if (NT_SUCCESS(status)) {
        /* The security subsystem already captures absolute descriptors in the caller's 32-bit layout. */
        InitializeObjectAttributes(object, in.ObjectName ? name : nullptr, in.Attributes,
                                   handle32(in.RootDirectory), pointer32(in.SecurityDescriptor));
        object->SecurityQualityOfService = pointer32(in.SecurityQualityOfService);
    }
    return status;
}

static NTSTATUS open_ktm(ULONG number, const ULONG *a)
{
    if (!a[0] || !within32(a[0], sizeof(ULONG)))
        return STATUS_ACCESS_VIOLATION;
    /* Match the native preflight and leave the caller's output unchanged on a failed open. */
    volatile UCHAR *output = pointer32(a[0]);
    for (ULONG i = 0; i < sizeof(ULONG); i++)
        output[i] = output[i];

    ULONG attributes = 0, string = 0, guid = 0, timeout = 0;
    switch (number) {
    case MIME_SVC_NtCreateTransactionManager:
    case MIME_SVC_NtOpenTransactionManager:
        attributes = a[2];
        string = a[3];
        guid = number == MIME_SVC_NtOpenTransactionManager ? a[4] : 0;
        break;
    case MIME_SVC_NtCreateTransaction:
        attributes = a[2];
        guid = a[3];
        timeout = a[8];
        string = a[9];
        break;
    case MIME_SVC_NtCreateResourceManager:
        attributes = a[4];
        guid = a[3];
        string = a[6];
        break;
    case MIME_SVC_NtCreateEnlistment:
        attributes = a[4];
        break;
    default:
        /* The native user-mode open-by-ID services ignore object attributes. */
        guid = a[3];
        break;
    }

    if (!within32(guid, sizeof(GUID)) || !within32(timeout, sizeof(LARGE_INTEGER)))
        return STATUS_ACCESS_VIOLATION;
    OBJECT_ATTRIBUTES object;
    UNICODE_STRING name, text;
    NTSTATUS status = capture_attributes(attributes, &object, &name);
    if (NT_SUCCESS(status))
        status = capture_string(string, &text);
    if (!NT_SUCCESS(status))
        return status;

    POBJECT_ATTRIBUTES oa = attributes ? &object : nullptr;
    PUNICODE_STRING us = string ? &text : nullptr;
    GUID *id = pointer32(guid);
    HANDLE h = nullptr;
    switch (number) {
    case MIME_SVC_NtCreateTransactionManager:
        status = NtCreateTransactionManager(&h, a[1], oa, us, a[4], a[5]);
        break;
    case MIME_SVC_NtOpenTransactionManager:
        status = NtOpenTransactionManager(&h, a[1], oa, us, id, a[5]);
        break;
    case MIME_SVC_NtCreateTransaction:
        status = NtCreateTransaction(&h, a[1], oa, id, handle32(a[4]), a[5], a[6], a[7], pointer32(timeout), us);
        break;
    case MIME_SVC_NtOpenTransaction:
        status = NtOpenTransaction(&h, a[1], nullptr, id, handle32(a[4]));
        break;
    case MIME_SVC_NtCreateResourceManager:
        status = NtCreateResourceManager(&h, a[1], handle32(a[2]), id, oa, a[5], us);
        break;
    case MIME_SVC_NtOpenResourceManager:
        status = NtOpenResourceManager(&h, a[1], handle32(a[2]), id, nullptr);
        break;
    case MIME_SVC_NtCreateEnlistment:
        status = NtCreateEnlistment(&h, a[1], handle32(a[2]), handle32(a[3]), oa, a[5], a[6], pointer32(a[7]));
        break;
    case MIME_SVC_NtOpenEnlistment:
        status = NtOpenEnlistment(&h, a[1], handle32(a[2]), id, nullptr);
        break;
    default:
        return STATUS_INVALID_SYSTEM_SERVICE;
    }
    if (NT_SUCCESS(status) && h) {
        /* Copyback can still fail if another thread unmaps or protects the output. */
        ULONG narrowed = (ULONG)(ULONG_PTR)h;
        NTSTATUS stored = NtWriteVirtualMemory(NtCurrentProcess(), pointer32(a[0]), &narrowed, sizeof(narrowed), nullptr);
        if (!NT_SUCCESS(stored)) {
            NtClose(h);
            return stored;
        }
    }
    return status;
}

NTSTATUS Mx32KtmCall(ULONG number, const ULONG *args, ULONG bytes)
{
    ULONG a[10] = {};
    if (bytes > sizeof(a))
        return STATUS_INVALID_SYSTEM_SERVICE;
    if (!within32((ULONG_PTR)args, bytes))
        return STATUS_ACCESS_VIOLATION;
    if (bytes)
        memcpy(a, args, bytes);

    HANDLE h = handle32(a[0]);
    PVOID buffer = pointer32(a[2]);
    PULONG returned = pointer32(a[4]);
    switch (number) {
    case MIME_SVC_NtCreateTransactionManager:
    case MIME_SVC_NtOpenTransactionManager:
    case MIME_SVC_NtCreateTransaction:
    case MIME_SVC_NtOpenTransaction:
    case MIME_SVC_NtCreateResourceManager:
    case MIME_SVC_NtOpenResourceManager:
    case MIME_SVC_NtCreateEnlistment:
    case MIME_SVC_NtOpenEnlistment:
        return open_ktm(number, a);

    case MIME_SVC_NtRenameTransactionManager: {
        UNICODE_STRING name;
        if (!within32(a[1], sizeof(GUID)))
            return STATUS_ACCESS_VIOLATION;
        NTSTATUS status = capture_string(a[0], &name);
        return NT_SUCCESS(status) ? NtRenameTransactionManager(a[0] ? &name : nullptr, pointer32(a[1])) : status;
    }
    case MIME_SVC_NtGetNotificationResourceManager:
        if (!within32(a[1], a[2]) || !within32(a[3], sizeof(LARGE_INTEGER)) || !within32(a[4], sizeof(ULONG)))
            return STATUS_ACCESS_VIOLATION;
        return NtGetNotificationResourceManager(h, (PVOID)(ULONG_PTR)(MIME_KTM_WOW_POINTER | a[1]), a[2],
                                               pointer32(a[3]), returned, a[5], a[6]);

#define KTM_QUERY(name) \
    case MIME_SVC_Nt##name: \
        if (!within32(a[2], a[3]) || !within32(a[4], sizeof(ULONG))) \
            return STATUS_ACCESS_VIOLATION; \
        return Nt##name(h, a[1], buffer, a[3], returned)
    KTM_QUERY(EnumerateTransactionObject);
    KTM_QUERY(QueryInformationEnlistment);
    KTM_QUERY(QueryInformationResourceManager);
    KTM_QUERY(QueryInformationTransaction);
    KTM_QUERY(QueryInformationTransactionManager);
#undef KTM_QUERY

    case MIME_SVC_NtSetInformationEnlistment:
        if (!within32(a[2], a[3]))
            return STATUS_ACCESS_VIOLATION;
        return NtSetInformationEnlistment(h, a[1], buffer, a[3]);
    case MIME_SVC_NtSetInformationTransaction:
        if (a[1] == 4) {
            if (a[3] != sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!a[2] || !within32(a[2], a[3]))
                return STATUS_ACCESS_VIOLATION;
            ULONG narrow;
            memcpy(&narrow, buffer, sizeof(narrow));
            HANDLE manager = handle32(narrow);
            return NtSetInformationTransaction(h, a[1], &manager, sizeof(manager));
        }
        if (!within32(a[2], a[3]))
            return STATUS_ACCESS_VIOLATION;
        return NtSetInformationTransaction(h, a[1], buffer, a[3]);
    case MIME_SVC_NtSetInformationResourceManager: {
        if (a[1] != 1)
            return STATUS_INVALID_INFO_CLASS;
        ULONG narrow[2];
        if (a[3] != sizeof(narrow))
            return STATUS_INFO_LENGTH_MISMATCH;
        if (!a[2] || !within32(a[2], a[3]))
            return STATUS_ACCESS_VIOLATION;
        memcpy(narrow, buffer, sizeof(narrow));
        struct { HANDLE Port; ULONG_PTR Key; } binding = {handle32(narrow[0]), narrow[1]};
        return NtSetInformationResourceManager(h, a[1], &binding, sizeof(binding));
    }
    case MIME_SVC_NtSetInformationTransactionManager:
        return NtSetInformationTransactionManager(h, a[1], buffer, a[3]);

#define KTM_CLOCK(name) \
    case MIME_SVC_Nt##name: \
        if (!within32(a[1], sizeof(LARGE_INTEGER))) \
            return STATUS_ACCESS_VIOLATION; \
        return Nt##name(h, pointer32(a[1]))
    KTM_CLOCK(CommitComplete);
    KTM_CLOCK(CommitEnlistment);
    KTM_CLOCK(PrePrepareComplete);
    KTM_CLOCK(PrePrepareEnlistment);
    KTM_CLOCK(PrepareComplete);
    KTM_CLOCK(PrepareEnlistment);
    KTM_CLOCK(ReadOnlyEnlistment);
    KTM_CLOCK(RollbackComplete);
    KTM_CLOCK(RollbackEnlistment);
    KTM_CLOCK(RollforwardTransactionManager);
    KTM_CLOCK(SinglePhaseReject);
#undef KTM_CLOCK

    case MIME_SVC_NtCommitTransaction:
        return NtCommitTransaction(h, (BOOLEAN)a[1]);
    case MIME_SVC_NtRollbackTransaction:
        return NtRollbackTransaction(h, (BOOLEAN)a[1]);
    case MIME_SVC_NtRecoverEnlistment:
        return NtRecoverEnlistment(h, pointer32(a[1]));
    case MIME_SVC_NtRecoverResourceManager:
        return NtRecoverResourceManager(h);
    case MIME_SVC_NtRecoverTransactionManager:
        return NtRecoverTransactionManager(h);
    case MIME_SVC_NtRegisterProtocolAddressInformation:
        if (!within32(a[1], sizeof(GUID)) || !within32(a[3], a[2]))
            return STATUS_ACCESS_VIOLATION;
        return NtRegisterProtocolAddressInformation(h, pointer32(a[1]), a[2], pointer32(a[3]), a[4]);
    case MIME_SVC_NtPropagationComplete:
        if (!within32(a[3], a[2]))
            return STATUS_ACCESS_VIOLATION;
        return NtPropagationComplete(h, a[1], a[2], pointer32(a[3]));
    case MIME_SVC_NtPropagationFailed:
        return NtPropagationFailed(h, a[1], (NTSTATUS)a[2]);
    case MIME_SVC_NtFreezeTransactions:
        if (!within32(a[0], sizeof(LARGE_INTEGER)) || !within32(a[1], sizeof(LARGE_INTEGER)))
            return STATUS_ACCESS_VIOLATION;
        return NtFreezeTransactions(pointer32(a[0]), pointer32(a[1]));
    case MIME_SVC_NtThawTransactions:
        return NtThawTransactions();
    default:
        return STATUS_INVALID_SYSTEM_SERVICE;
    }
}
