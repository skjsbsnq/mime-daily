#include <mime/win32/winbase.h>
#include <mime/ntrtl.h>

typedef NTSTATUS(NTAPI *PFN_NtAllocateReserveObject)(PHANDLE, PVOID, ULONG);
typedef NTSTATUS(NTAPI *PFN_NtSetIoCompletionEx)(HANDLE, HANDLE, PVOID, PVOID, NTSTATUS, ULONG_PTR);
typedef NTSTATUS(NTAPI *PFN_NtRemoveIoCompletion)(HANDLE, PVOID *, PVOID *, PIO_STATUS_BLOCK, PLARGE_INTEGER);
typedef NTSTATUS(NTAPI *PFN_NtQueryIoCompletion)(HANDLE, ULONG, PVOID, ULONG, PULONG);
typedef NTSTATUS(NTAPI *PFN_NtClose)(HANDLE);

#ifndef STATUS_OBJECT_TYPE_MISMATCH
#define STATUS_OBJECT_TYPE_MISMATCH ((NTSTATUS)0xC0000024L)
#endif
#ifndef STATUS_INVALID_HANDLE
#define STATUS_INVALID_HANDLE ((NTSTATUS)0xC0000008L)
#endif

static unsigned failures;

static void check(BOOL ok, const char *text)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, text, lstrlenA(text), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

/* the packet a port holds for a key, or the status of removing one. */
static NTSTATUS take(HANDLE port, PFN_NtRemoveIoCompletion remove, PVOID *key, PVOID *apc, IO_STATUS_BLOCK *iosb)
{
    *key = nullptr;
    *apc = nullptr;
    iosb->Status = (NTSTATUS)0x7FFF0000;
    iosb->Information = 0;
    LARGE_INTEGER timeout = {};
    return remove(port, key, apc, iosb, &timeout);
}

static ULONG depth_of(HANDLE port, PFN_NtQueryIoCompletion query)
{
    LONG depth = -1;
    ULONG returned = 0;
    if (query(port, 0, &depth, sizeof(depth), &returned) != 0 || returned != sizeof(depth))
        return 0xFFFFFFFFu;
    return (ULONG)depth;
}

void mainCRTStartup(void)
{
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    PFN_NtAllocateReserveObject pAllocate =
        (PFN_NtAllocateReserveObject)GetProcAddress(nt, "NtAllocateReserveObject");
    PFN_NtSetIoCompletionEx pSetEx = (PFN_NtSetIoCompletionEx)GetProcAddress(nt, "NtSetIoCompletionEx");
    PFN_NtRemoveIoCompletion pRemove = (PFN_NtRemoveIoCompletion)GetProcAddress(nt, "NtRemoveIoCompletion");
    PFN_NtQueryIoCompletion pQuery = (PFN_NtQueryIoCompletion)GetProcAddress(nt, "NtQueryIoCompletion");
    PFN_NtClose pClose = (PFN_NtClose)GetProcAddress(nt, "NtClose");
    check(pAllocate && pSetEx && pRemove && pQuery && pClose, "resolved ntdll reserve and completion APIs");
    if (!(pAllocate && pSetEx && pRemove && pQuery && pClose))
        ExitProcess(1);

    HANDLE port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
    check(port != nullptr, "CreateIoCompletionPort");
    if (!port)
        ExitProcess(1);

    /* Allocation argument checks. */
    HANDLE reserve0 = nullptr;
    NTSTATUS st = pAllocate(nullptr, nullptr, 0);
    check(st == STATUS_INVALID_PARAMETER, "NtAllocateReserveObject rejects a null handle pointer");
    st = pAllocate(&reserve0, nullptr, 2);
    check(st == STATUS_INVALID_PARAMETER && reserve0 == nullptr, "NtAllocateReserveObject rejects a type above one");
    HANDLE reserve1 = nullptr;
    st = pAllocate(&reserve0, nullptr, 0);
    check(st == 0 && reserve0 != nullptr, "NtAllocateReserveObject type 0 (UserApcReserve)");
    st = pAllocate(&reserve1, nullptr, 1);
    check(st == 0 && reserve1 != nullptr && reserve1 != reserve0, "NtAllocateReserveObject type 1 (IoCompletionReserve)");

    /* A reserve object carries one packet; taking it frees the reservation again. */
    PVOID key = nullptr, apc = nullptr;
    IO_STATUS_BLOCK iosb = {};
    st = pSetEx(port, reserve1, (PVOID)0x1111, (PVOID)0x2222, (NTSTATUS)0x40000003, 0x3333);
    check(st == 0 && depth_of(port, pQuery) == 1, "NtSetIoCompletionEx posts the first packet into the reserve");
    st = take(port, pRemove, &key, &apc, &iosb);
    check(st == 0 && key == (PVOID)0x1111 && apc == (PVOID)0x2222 && iosb.Status == (NTSTATUS)0x40000003 &&
              iosb.Information == 0x3333,
          "the reserved packet keeps its key, context, status and information");

    st = pSetEx(port, reserve1, (PVOID)0x4444, (PVOID)0x5555, 0, 0x6666);
    check(st == 0 && depth_of(port, pQuery) == 1, "the reserve is free again after its packet was taken");
    st = take(port, pRemove, &key, &apc, &iosb);
    check(st == 0 && key == (PVOID)0x4444 && apc == (PVOID)0x5555 && iosb.Information == 0x6666,
          "reused reserve packet values");

    /* While the reserved packet is queued a second post uses an ordinary packet instead. */
    st = pSetEx(port, reserve1, (PVOID)0x5151, (PVOID)0x5252, 0, 0x5353);
    check(st == 0, "post reserved packet");
    st = pSetEx(port, reserve1, (PVOID)0x6161, (PVOID)0x6262, 0, 0x6363);
    check(st == 0 && depth_of(port, pQuery) == 2, "an in-use reserve falls back to an ordinary packet");
    PVOID key_a = nullptr, key_b = nullptr;
    st = take(port, pRemove, &key_a, &apc, &iosb);
    check(st == 0 && key_a == (PVOID)0x5151 && iosb.Information == 0x5353, "first of the pair is the reserved packet");
    st = take(port, pRemove, &key_b, &apc, &iosb);
    check(st == 0 && key_b == (PVOID)0x6161 && iosb.Information == 0x6363, "second of the pair is the ordinary packet");
    st = pSetEx(port, reserve1, (PVOID)0x7171, nullptr, 0, 0x7373);
    check(st == 0 && depth_of(port, pQuery) == 1, "reserve is free once the reserved packet was taken");
    take(port, pRemove, &key, &apc, &iosb);

    /* Invalid and wrong-type reserves are rejected before anything is queued. */
    st = pSetEx(port, reserve0, (PVOID)0x8181, nullptr, 0, 0x8282);
    check(st == STATUS_OBJECT_TYPE_MISMATCH && depth_of(port, pQuery) == 0,
          "a UserApcReserve is not an i/o completion reserve");
    st = pSetEx(port, port, (PVOID)0x8181, nullptr, 0, 0x8282);
    check(st == STATUS_OBJECT_TYPE_MISMATCH && depth_of(port, pQuery) == 0, "a port is not a reserve");
    st = pSetEx(port, (HANDLE)(ULONG_PTR)0x7ff0, (PVOID)0x8181, nullptr, 0, 0x8282);
    check(st == STATUS_INVALID_HANDLE && depth_of(port, pQuery) == 0, "an invalid reserve handle is rejected");
    st = pSetEx(port, nullptr, (PVOID)0x9191, nullptr, 0, 0x9292);
    check(st == 0 && depth_of(port, pQuery) == 1, "a null reserve posts an ordinary packet");
    st = take(port, pRemove, &key, &apc, &iosb);
    check(st == 0 && key == (PVOID)0x9191 && iosb.Information == 0x9292, "ordinary packet values");

    /* A packet in flight keeps its reserve object alive after the handle closes. */
    st = pSetEx(port, reserve1, (PVOID)0xa1a1, nullptr, 0, 0xa2a2);
    check(st == 0, "post packet before closing the reserve handle");
    check(pClose(reserve1) == 0, "close the reserve handle while its packet is queued");
    st = take(port, pRemove, &key, &apc, &iosb);
    check(st == 0 && key == (PVOID)0xa1a1 && iosb.Information == 0xa2a2, "queued packet survives closing its reserve");
    st = pSetEx(port, reserve1, (PVOID)0xb1b1, nullptr, 0, 0);
    check(st == STATUS_INVALID_HANDLE, "a closed reserve handle is rejected");

    if (reserve0)
        pClose(reserve0);
    pClose(port);
    if (!failures)
        check(TRUE, "REGRESSION PASS reserve-object");
    ExitProcess(failures ? 1 : 0);
}
