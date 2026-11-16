#include "private.h"

/*
 * The direct AFD create path can open a real host ICMP datagram (ping) socket without Winsock's TCP/UDP-only
 * protocol catalog. SOCK_RAW is rejected by the host transport. A ping datagram does not carry the IPv4 header,
 * and the current receive ABI has no IP options/TTL or full ICMP error metadata. Consequently an endpoint may
 * open and close, but IcmpSendEcho cannot yet produce a complete Windows reply. Do not fabricate a reply, report
 * a timeout for an unsent request, or create a dummy file/event and call it an ICMP endpoint.
 */
static NTSTATUS icmp_control(HANDLE handle, ULONG code, void *input, ULONG length, void *output, ULONG out_length)
{
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event)
        return STATUS_INSUFFICIENT_RESOURCES;
    IO_STATUS_BLOCK io = {};
    NTSTATUS status = NtDeviceIoControlFile(handle, event, nullptr, nullptr, &io,
                                           code, input, length, output, out_length);
    if (status == STATUS_PENDING) {
        WaitForSingleObject(event, INFINITE);
        status = io.Status;
    }
    CloseHandle(event);
    if (status == STATUS_SUCCESS && out_length && io.Information != out_length)
        return STATUS_INFO_LENGTH_MISMATCH;
    return status;
}

static DWORD icmp_error(NTSTATUS status)
{
    switch (MimeAfdError(status)) {
    case WSAEACCES:
        return ERROR_ACCESS_DENIED;
    case WSAEPROTONOSUPPORT:
    case WSAESOCKTNOSUPPORT:
    case WSAEOPNOTSUPP:
    case WSAEAFNOSUPPORT:
        return ERROR_NOT_SUPPORTED;
    case WSAENOBUFS:
        return ERROR_NOT_ENOUGH_MEMORY;
    default:
        return RtlNtStatusToDosError(status);
    }
}

static BOOL icmp_handle(HANDLE handle)
{
    if (!handle || handle == INVALID_HANDLE_VALUE) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    MIME_AFD_STATE state = {};
    NTSTATUS status = icmp_control(handle, IOCTL_AFD_STATE, nullptr, 0, &state, sizeof(state));
    if (status != STATUS_SUCCESS) {
        DWORD error = MimeAfdError(status) == WSAENOTSOCK || status == STATUS_INVALID_DEVICE_REQUEST
                          ? ERROR_INVALID_HANDLE : icmp_error(status);
        SetLastError(error);
        return FALSE;
    }
    if (state.Family != AF_INET || state.Type != SOCK_DGRAM || state.Protocol != IPPROTO_ICMP) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return TRUE;
}

HANDLE WINAPI IcmpCreateFile(void)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(MIME_AFD_DEVICE);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, 0, nullptr, nullptr);
    IO_STATUS_BLOCK io;
    HANDLE handle;
    NTSTATUS status = NtCreateFile(&handle, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &io, nullptr, 0,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, 0, nullptr, 0);
    if (!NT_SUCCESS(status)) {
        SetLastError(RtlNtStatusToDosError(status));
        return INVALID_HANDLE_VALUE;
    }
    MIME_AFD_CREATE create = {AF_INET, SOCK_DGRAM, IPPROTO_ICMP};
    status = icmp_control(handle, IOCTL_AFD_CREATE, &create, sizeof(create), nullptr, 0);
    if (!NT_SUCCESS(status)) {
        NtClose(handle);
        SetLastError(icmp_error(status));
        return INVALID_HANDLE_VALUE;
    }
    return handle;
}

BOOL WINAPI IcmpCloseHandle(HANDLE handle)
{
    /* An event, ordinary file or TCP/UDP socket is not ours: never blindly close a caller-supplied handle. */
    if (!icmp_handle(handle))
        return FALSE;
    NTSTATUS status = NtClose(handle);
    if (!NT_SUCCESS(status)) {
        SetLastError(RtlNtStatusToDosError(status));
        return FALSE;
    }
    return TRUE;
}

DWORD WINAPI IcmpSendEcho(HANDLE handle, IPAddr destination, LPVOID request, WORD request_size,
                         PIP_OPTION_INFORMATION options, LPVOID reply, DWORD reply_size, DWORD timeout)
{
    if (!icmp_handle(handle))
        return 0;
    if (!reply || (request_size && !request) || (options && options->OptionsSize && !options->OptionsData)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    /* Windows requires room for the reply, echoed data, and eight extra bytes for an ICMP error. */
    if (reply_size < sizeof(ICMP_ECHO_REPLY32) + (ULONG)request_size + 8) {
        SetLastError(IP_BUF_TOO_SMALL);
        return 0;
    }
    /* No packet is sent and no output buffer is changed until complete echo/error semantics are supported. */
    SetLastError(ERROR_NOT_SUPPORTED);
    return 0;
}
