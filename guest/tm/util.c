#include "tm.h"

static KSPIN_LOCK g_guid_lock;
static ULONG64 g_guid_last;
static UCHAR g_guid_node[8];
NTSTATUS TmpSeedGuids(void)
{
    NTSTATUS status = MimeJournalRandom(g_guid_node, sizeof(g_guid_node));
    g_guid_node[2] |= 1;
    return status;
}

/*
 * ExUuidCreate makes time based identifiers: 100 ns since 1582 in the first three fields, a clock sequence and a
 * node. without a network card the node is random with the multicast bit set, which is what this does.
 */
void TmpCreateGuid(GUID *guid)
{
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    ULONG64 time = (ULONG64)now.QuadPart + 0x146BF33E42C000ull;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_guid_lock);
    if (time <= g_guid_last)
        time = g_guid_last + 1;
    g_guid_last = time;
    UCHAR node[8];
    memcpy(node, g_guid_node, sizeof(node));
    KeReleaseSpinLock(&g_guid_lock, irql);
    guid->Data1 = (ULONG)time;
    guid->Data2 = (USHORT)(time >> 32);
    guid->Data3 = (USHORT)(((time >> 48) & 0x0FFF) | 0x1000);
    memcpy(guid->Data4, node, sizeof(node));
    guid->Data4[0] = (UCHAR)((node[0] & 0x3F) | 0x80);
}

PVOID TmpAllocate(SIZE_T size, ULONG tag)
{
    PVOID p = ExAllocatePool2(POOL_FLAG_NON_PAGED, size ? size : 1, tag);
    if (p)
        memset(p, 0, size ? size : 1);
    return p;
}

void TmpFree(PVOID p)
{
    if (p)
        ExFreePool(p);
}

void TmpLock(PKMUTANT mutex)
{
    KeWaitForSingleObject(mutex, Executive, KernelMode, FALSE, nullptr);
}

void TmpUnlock(PKMUTANT mutex)
{
    KeReleaseMutex(mutex, FALSE);
}

NTSTATUS TmpDuplicateString(PCUNICODE_STRING source, PUNICODE_STRING copy)
{
    copy->Length = copy->MaximumLength = 0;
    copy->Buffer = nullptr;
    if (!source || !source->Length)
        return STATUS_SUCCESS;
    copy->Buffer = TmpAllocate(source->Length, TM_TAG('s', 'C'));
    if (!copy->Buffer)
        return STATUS_NO_MEMORY;
    memcpy(copy->Buffer, source->Buffer, source->Length);
    copy->Length = copy->MaximumLength = source->Length;
    return STATUS_SUCCESS;
}

void TmpFreeString(PUNICODE_STRING string)
{
    TmpFree(string->Buffer);
    string->Buffer = nullptr;
    string->Length = string->MaximumLength = 0;
}

static BOOLEAN user_range(const void *address, SIZE_T length)
{
    ULONG_PTR start = (ULONG_PTR)address;
    return start + length >= start && start + length <= MmUserProbeAddress;
}

/*
 * a string of the caller, in pool. a user mode caller's empty string counts as no string, as the services of tm.sys
 * have it, while a kernel mode caller's is taken as it stands.
 */
NTSTATUS TmpCaptureString(KPROCESSOR_MODE mode, PCUNICODE_STRING user, PUNICODE_STRING copy, BOOLEAN *present)
{
    *present = FALSE;
    copy->Length = copy->MaximumLength = 0;
    copy->Buffer = nullptr;
    if (!user)
        return STATUS_SUCCESS;
    if (mode == KernelMode) {
        *present = TRUE;
        return TmpDuplicateString(user, copy);
    }
    UNICODE_STRING s;
    NTSTATUS status = MimeCopyFromUser(&s, user, sizeof(s));
    if (!NT_SUCCESS(status))
        return status;
    if (!s.Length)
        return STATUS_SUCCESS;
    if ((s.Length & 1) || s.Length > s.MaximumLength)
        return STATUS_INVALID_PARAMETER;
    if ((ULONG_PTR)s.Buffer & 1)
        return STATUS_DATATYPE_MISALIGNMENT;
    copy->Buffer = TmpAllocate(s.Length, TM_TAG('s', 'C'));
    if (!copy->Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    status = MimeCopyFromUser(copy->Buffer, s.Buffer, s.Length);
    if (!NT_SUCCESS(status)) {
        TmpFreeString(copy);
        return status;
    }
    copy->Length = copy->MaximumLength = s.Length;
    *present = TRUE;
    return STATUS_SUCCESS;
}

NTSTATUS TmpCaptureValue(KPROCESSOR_MODE mode, const void *user, PVOID copy, ULONG length, ULONG alignment)
{
    if (mode == KernelMode) {
        memcpy(copy, user, length);
        return STATUS_SUCCESS;
    }
    if (alignment > 1 && ((ULONG_PTR)user & (alignment - 1)))
        return STATUS_DATATYPE_MISALIGNMENT;
    return MimeCopyFromUser(copy, user, length);
}

/* TmpProbeAndCaptureBuffer of tm.sys 26300: a copy in pool of what a user mode caller passed. */
NTSTATUS TmpCaptureBuffer(KPROCESSOR_MODE mode, const void *user, ULONG length, ULONG alignment, PVOID *copy)
{
    *copy = nullptr;
    if (length && alignment > 1 && ((ULONG_PTR)user & (alignment - 1)))
        return STATUS_DATATYPE_MISALIGNMENT;
    PVOID p = TmpAllocate(length, TM_TAG('C', 'b'));
    if (!p)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = TmpCaptureValue(mode, user, p, length, 1);
    if (!NT_SUCCESS(status)) {
        TmpFree(p);
        return status;
    }
    *copy = p;
    return STATUS_SUCCESS;
}

/* what ProbeForWrite tells of a buffer the answer goes to, without raising. */
NTSTATUS TmpProbeWrite(KPROCESSOR_MODE mode, PVOID user, ULONG length, ULONG alignment)
{
    if (mode == KernelMode || !length)
        return STATUS_SUCCESS;
    if (alignment > 1 && ((ULONG_PTR)user & (alignment - 1)))
        return STATUS_DATATYPE_MISALIGNMENT;
    return user_range(user, length) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

NTSTATUS TmpStore(KPROCESSOR_MODE mode, PVOID user, const void *source, ULONG length)
{
    if (mode == KernelMode) {
        memcpy(user, source, length);
        return STATUS_SUCCESS;
    }
    return MimeCopyToUser(user, source, length);
}

/* a handle to an object found by its identifier, checked against its descriptor for a user mode caller. */
NTSTATUS TmpOpenByPointer(PVOID object, ULONG attributes, ACCESS_MASK access, KPROCESSOR_MODE mode, PHANDLE handle)
{
    ACCESS_MASK granted;
    NTSTATUS status = ObCheckOpenAccess(object, access, mode, &granted);
    if (!NT_SUCCESS(status))
        return status;
    if (mode == UserMode)
        attributes &= ~(ULONG)OBJ_KERNEL_HANDLE;
    ObReferenceObject(object);
    return ObInsertObject(object, granted, attributes, handle);
}

/*
 * the attributes of a new object, captured before anything is made of it. a kernel mode caller's are used as they
 * stand.
 */
NTSTATUS TmpCaptureAttributes(KPROCESSOR_MODE mode, POBJECT_ATTRIBUTES user, TM_ATTRIBUTES *captured)
{
    captured->Name.Buffer = nullptr;
    captured->Use = user;
    if (mode == KernelMode || !user)
        return STATUS_SUCCESS;
    NTSTATUS status = ObCaptureObjectAttributes(user, &captured->Copy, &captured->Name);
    if (!NT_SUCCESS(status))
        return status;
    captured->Copy.Attributes &= ~(ULONG)OBJ_KERNEL_HANDLE;
    if ((captured->Copy.Attributes & OBJ_PERMANENT) && !MimeCurrentHasPrivilege(16)) {
        TmpFreeString(&captured->Name);
        return STATUS_PRIVILEGE_NOT_HELD;
    }
    captured->Use = &captured->Copy;
    return STATUS_SUCCESS;
}

void TmpReleaseAttributes(TM_ATTRIBUTES *captured)
{
    TmpFree(captured->Name.Buffer);
    captured->Name.Buffer = nullptr;
}

/* like ProbeForWriteHandle: the caller's value is read and written back, so a bad pointer fails before the work. */
NTSTATUS TmpProbeHandle(KPROCESSOR_MODE mode, PHANDLE user)
{
    HANDLE value;
    if (mode == KernelMode)
        return STATUS_SUCCESS;
    NTSTATUS status = MimeCopyFromUser(&value, user, sizeof(value));
    return NT_SUCCESS(status) ? MimeCopyToUser(user, &value, sizeof(value)) : status;
}

NTSTATUS TmpProbeUlong(KPROCESSOR_MODE mode, PULONG user)
{
    ULONG value;
    if (mode == KernelMode || !user)
        return STATUS_SUCCESS;
    NTSTATUS status = MimeCopyFromUser(&value, user, sizeof(value));
    return NT_SUCCESS(status) ? MimeCopyToUser(user, &value, sizeof(value)) : status;
}

NTSTATUS TmpStoreHandle(KPROCESSOR_MODE mode, PHANDLE user, HANDLE handle)
{
    NTSTATUS status = TmpStore(mode, user, &handle, sizeof(handle));
    if (!NT_SUCCESS(status))
        ZwClose(handle);
    return status;
}
