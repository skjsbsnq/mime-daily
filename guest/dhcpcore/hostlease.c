#include "dhcpcore_private.h"
#include <mime/afd.h>
#include <mime/dhcp6.h>
#include <mime/ntapi.h>

/* Keep the output storage live until the synchronous AFD request completes. */
DWORD DhcpReadHostSnapshot(MimeDhcp6Snapshot *snapshot)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(MIME_AFD_DEVICE);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    IO_STATUS_BLOCK io = {};
    HANDLE file;
    NTSTATUS status = NtCreateFile(&file, GENERIC_READ | SYNCHRONIZE, &oa, &io, nullptr, 0,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                                   FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0);
    if (status < 0)
        return RtlNtStatusToDosError(status);
    status = NtDeviceIoControlFile(file, nullptr, nullptr, nullptr, &io, IOCTL_AFD_DHCP6,
                                   nullptr, 0, snapshot, sizeof(*snapshot));
    if (status == STATUS_PENDING) {
        status = NtWaitForSingleObject(file, FALSE, nullptr);
        if (status >= 0)
            status = io.Status;
    }
    NtClose(file);
    if (status < 0)
        return RtlNtStatusToDosError(status);
    return io.Information == sizeof(*snapshot) ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}
