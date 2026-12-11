#include "../ntos.h"
#include <mime/tpm.h>

static NTSTATUS NTAPI tpm_request(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR transferred = 0;
    if (stack->MajorFunction == IRP_MJ_CREATE && stack->FileObject->FileName.Length)
        status = STATUS_OBJECT_NAME_NOT_FOUND;
    else if (stack->MajorFunction == IRP_MJ_CREATE)
        transferred = FILE_OPENED;
    else if (stack->MajorFunction == IRP_MJ_DEVICE_CONTROL) {
        ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
        ULONG in = stack->Parameters.DeviceIoControl.InputBufferLength;
        ULONG out = stack->Parameters.DeviceIoControl.OutputBufferLength;
        PUCHAR buffer = irp->AssociatedIrp.SystemBuffer;
        BOOLEAN query = code == IOCTL_MIME_TPM_PROPERTY && out >= sizeof(ULONG64) &&
                        (in == sizeof(ULONG) || in == sizeof(MimeTpmQuery));
        BOOLEAN cancel = code == IOCTL_MIME_TPM_CANCEL && in == sizeof(ULONG64) && !out;
        if (query || cancel) {
            MimeTpmQuery request = {};
            if (cancel) {
                memcpy(&request.request, buffer, sizeof(request.request));
            } else if (in == sizeof(ULONG)) {
                memcpy(&request.property, buffer, sizeof(request.property));
            } else {
                memcpy(&request, buffer, sizeof(request));
            }
            ULONG64 value = 0;
            ULONG64 property = cancel ? MIME_TPM_CANCEL_PROPERTY : request.property;
            ULONG64 rc = request.reserved ? MIME_HC_STATUS_INVALID :
                         HalHypercallUnlocked(MIME_HC_TPM_PROPERTY, property, (ULONG_PTR)PsGetCurrentProcessId(),
                                              request.request, 0, 0, 0, &value);
            switch (rc) {
            case MIME_HC_STATUS_OK:
                if (query) {
                    memcpy(buffer, &value, sizeof(value));
                    transferred = sizeof(value);
                }
                break;
            case MIME_HC_STATUS_INVALID: status = STATUS_INVALID_PARAMETER; break;
            case MIME_HC_STATUS_NOT_FOUND: status = STATUS_NOT_FOUND; break;
            case MIME_HC_STATUS_UNSUPPORTED: status = STATUS_NO_SUCH_DEVICE; break;
            case MIME_HC_STATUS_ACCESS_DENIED: status = STATUS_ACCESS_DENIED; break;
            case MIME_HC_STATUS_TIMEOUT: status = (NTSTATUS)0xC00000B5L; break; /* STATUS_IO_TIMEOUT */
            case MIME_HC_STATUS_CANCELLED: status = STATUS_CANCELLED; break;
            case MIME_HC_STATUS_BUSY: status = STATUS_DEVICE_BUSY; break;
            default: status = STATUS_IO_DEVICE_ERROR; break;
            }
        } else if (code == IOCTL_MIME_TPM_RANDOM && !in && out && out <= 64) {
            /* A software TPM random request. Its nonpaged IRP may straddle a page. */
            for (ULONG done = 0; done < out;) {
                ULONG n = PAGE_SIZE - ((ULONG_PTR)(buffer + done) & (PAGE_SIZE - 1));
                if (n > out - done)
                    n = out - done;
                LARGE_INTEGER pa = MmGetPhysicalAddress(buffer + done);
                if (!pa.QuadPart || HalHypercall(MIME_HC_RANDOM_BYTES, pa.QuadPart, n, 0, 0, 0, 0, nullptr)) {
                    status = STATUS_IO_DEVICE_ERROR;
                    break;
                }
                done += n;
            }
            if (NT_SUCCESS(status))
                transferred = out;
        } else
            status = STATUS_INVALID_DEVICE_REQUEST;
    }
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = transferred;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS NTAPI tpm_entry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    driver->MajorFunction[IRP_MJ_CREATE] = tpm_request;
    driver->MajorFunction[IRP_MJ_CLEANUP] = tpm_request;
    driver->MajorFunction[IRP_MJ_CLOSE] = tpm_request;
    driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = tpm_request;
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\MimeTpm");
    PDEVICE_OBJECT device;
    NTSTATUS status = IoCreateDevice(driver, 0, &name, FILE_DEVICE_UNKNOWN, 0, FALSE, &device);
    if (NT_SUCCESS(status)) {
        device->Flags |= DO_BUFFERED_IO;
        device->Flags &= ~DO_DEVICE_INITIALIZING;
    }
    return status;
}

void IopInitializeTpm(void)
{
    NTSTATUS status = IoCreateDriver(L"\\Driver\\MimeTpm", tpm_entry, nullptr);
    if (NT_SUCCESS(status))
        ObCreateSymbolicLink(L"\\GLOBAL??\\MimeTpm", L"\\Device\\MimeTpm");
    else
        KiLogPrintf("TPM property device initialization failed: %08x", status);
}
