#include "tm.h"

static KMUTANT g_protocol_mutex;
static LIST_ENTRY g_protocols;
static ULONG g_information_length;

void TmpInitializeProtocols(void)
{
    KeInitializeMutex(&g_protocol_mutex, 0);
    InitializeListHead(&g_protocols);
}

/* the caller holds the mutex of the protocols. */
static void delete_protocol(TM_PROTOCOL *protocol)
{
    RemoveEntryList(&protocol->RmEntry);
    RemoveEntryList(&protocol->GlobalEntry);
    g_information_length -= protocol->InformationLength;
    if (protocol->Information)
        TmpFree(protocol->Information);
    ObDereferenceObject(protocol->ResourceManager);
    TmpFree(protocol);
}

/* the caller holds the mutex of the resource manager. */
void TmpDeleteProtocolsResourceManager(PKRESOURCEMANAGER rm)
{
    TmpLock(&g_protocol_mutex);
    while (!IsListEmpty(&rm->ProtocolListHead))
        delete_protocol(CONTAINING_RECORD(rm->ProtocolListHead.Flink, TM_PROTOCOL, RmEntry));
    TmpUnlock(&g_protocol_mutex);
}

/*
 * TmRegisterProtocolAddressInformation of tm.sys 26300: a resource manager that is online registers a protocol once
 * for the whole system, with the address information other managers are told. the protocol keeps the manager.
 */
static NTSTATUS register_protocol(PKRESOURCEMANAGER rm, const GUID *id, ULONG length, PVOID information)
{
    NTSTATUS status = STATUS_SUCCESS;
    TmpLock(&rm->Mutex);
    TmpLock(&g_protocol_mutex);
    if (rm->State != KResourceManagerOnline) {
        status = STATUS_UNSUCCESSFUL;
    } else if (g_information_length + length < g_information_length || g_information_length > 0x7FFFFFFF) {
        status = STATUS_INSUFFICIENT_RESOURCES;
    } else {
        for (PLIST_ENTRY entry = g_protocols.Flink; entry != &g_protocols; entry = entry->Flink)
            if (!memcmp(&CONTAINING_RECORD(entry, TM_PROTOCOL, GlobalEntry)->ProtocolId, id, sizeof(GUID)))
                status = STATUS_CRM_PROTOCOL_ALREADY_EXISTS_;
    }
    TM_PROTOCOL *protocol = NT_SUCCESS(status) ? TmpAllocate(sizeof(*protocol), TM_TAG('P', 'r')) : nullptr;
    if (NT_SUCCESS(status) && !protocol)
        status = STATUS_INSUFFICIENT_RESOURCES;
    if (protocol) {
        memset(protocol, 0, sizeof(*protocol));
        protocol->ProtocolId = *id;
        protocol->InformationLength = length;
        protocol->Information = length ? information : nullptr;
        protocol->ResourceManager = rm;
        ObReferenceObject(rm);
        InsertTailList(&rm->ProtocolListHead, &protocol->RmEntry);
        InsertTailList(&g_protocols, &protocol->GlobalEntry);
        g_information_length += length;
    }
    TmpUnlock(&g_protocol_mutex);
    TmpUnlock(&rm->Mutex);
    return status;
}

/* the options name forms of registration tm.sys 26300 refuses too: STATUS_NOT_SUPPORTED. */
NTSTATUS NTAPI NtRegisterProtocolAddressInformation(HANDLE handle, GUID *id, ULONG length, PVOID information,
                                                    ULONG options)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    GUID protocol;
    PVOID copy = nullptr;
    NTSTATUS status = STATUS_SUCCESS;
    if (mode != KernelMode) {
        if ((ULONG_PTR)id & 3)
            return STATUS_DATATYPE_MISALIGNMENT;
        if (length)
            status = TmpCaptureBuffer(mode, information, length, 1, &copy);
        if (NT_SUCCESS(status))
            status = TmpCaptureValue(mode, id, &protocol, sizeof(protocol), 1);
    } else {
        protocol = *id;
        copy = information;
    }
    if (NT_SUCCESS(status) && options > 3)
        status = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(status) && options)
        status = STATUS_NOT_SUPPORTED;
    PKRESOURCEMANAGER rm = nullptr;
    if (NT_SUCCESS(status))
        status = ObReferenceObjectByHandle(handle, RESOURCEMANAGER_REGISTER_PROTOCOL, TmResourceManagerObjectType, mode,
                                           (PVOID *)&rm, nullptr);
    if (NT_SUCCESS(status)) {
        status = register_protocol(rm, &protocol, length, copy);
        ObDereferenceObject(rm);
    }
    if (!NT_SUCCESS(status) && copy && mode != KernelMode)
        TmpFree(copy);
    return status;
}

/*
 * a propagation request is made when a transaction is pushed to another transaction manager, which nothing here
 * does yet. so no resource manager has one pending, and a cookie names none: TmpFindPropagationRequest of tm.sys
 * 26300 answers STATUS_OBJECT_NAME_NOT_FOUND for that.
 */
NTSTATUS NTAPI TmPropagationComplete(PKRESOURCEMANAGER rm, ULONG cookie, ULONG length, PVOID buffer)
{
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

NTSTATUS NTAPI TmPropagationFailed(PKRESOURCEMANAGER rm, ULONG cookie, NTSTATUS failure)
{
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

NTSTATUS NTAPI NtPropagationComplete(HANDLE handle, ULONG cookie, ULONG length, PVOID buffer)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    PVOID copy = nullptr;
    NTSTATUS status = STATUS_SUCCESS;
    if (mode != KernelMode && length)
        status = TmpCaptureBuffer(mode, buffer, length, 1, &copy);
    PKRESOURCEMANAGER rm = nullptr;
    if (NT_SUCCESS(status))
        status = ObReferenceObjectByHandle(handle, RESOURCEMANAGER_COMPLETE_PROPAGATION, TmResourceManagerObjectType,
                                           mode, (PVOID *)&rm, nullptr);
    if (NT_SUCCESS(status)) {
        status = TmPropagationComplete(rm, cookie, length, mode != KernelMode ? copy : buffer);
        ObDereferenceObject(rm);
    }
    if (copy)
        TmpFree(copy);
    return status;
}

NTSTATUS NTAPI NtPropagationFailed(HANDLE handle, ULONG cookie, NTSTATUS failure)
{
    PKRESOURCEMANAGER rm = nullptr;
    NTSTATUS status = ObReferenceObjectByHandle(handle, RESOURCEMANAGER_COMPLETE_PROPAGATION,
                                                TmResourceManagerObjectType, ExGetPreviousMode(), (PVOID *)&rm, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    status = TmPropagationFailed(rm, cookie, failure);
    ObDereferenceObject(rm);
    return status;
}

/* both take a request only this module hands out, and it hands out none. */
NTSTATUS NTAPI TmCancelPropagationRequest(PVOID request)
{
    return STATUS_INVALID_PARAMETER;
}

NTSTATUS NTAPI TmEndPropagationRequest(PVOID request)
{
    return STATUS_INVALID_PARAMETER;
}
