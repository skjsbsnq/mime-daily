#include "../ntos.h"
#include "../se/se.h"
#include <mime/bluetooth.h>

#define BT_LOCAL_INFO 0x00410000u
#define BT_DEVICE_INFO 0x00410008u

static NTSTATUS host_status(ULONG64 status)
{
    switch (status) {
    case MIME_HC_STATUS_OK: return STATUS_SUCCESS;
    case MIME_HC_STATUS_INVALID: return STATUS_INVALID_PARAMETER;
    case MIME_HC_STATUS_UNSUPPORTED: return STATUS_NOT_SUPPORTED;
    case MIME_HC_STATUS_ACCESS_DENIED: return STATUS_ACCESS_DENIED;
    case MIME_HC_STATUS_NO_MEMORY: return STATUS_INSUFFICIENT_RESOURCES;
    case MIME_HC_STATUS_NOT_FOUND: return STATUS_NOT_FOUND;
    case MIME_HC_STATUS_BUSY: return STATUS_DEVICE_BUSY;
    case MIME_HC_STATUS_TIMEOUT: return (NTSTATUS)0xc00000b5;
    case MIME_BT_RADIO_GONE: return STATUS_DEVICE_NOT_CONNECTED;
    case MIME_BT_OVERFLOW: return (NTSTATUS)0xc007006f; /* ERROR_BUFFER_OVERFLOW, not a short output buffer */
    case MIME_BT_RETRY: return STATUS_RETRY;
    default: return STATUS_IO_DEVICE_ERROR;
    }
}

static NTSTATUS bt_host(unsigned op, void *page, ULONG size)
{
    return host_status(HalHypercallUnlocked(MIME_HC_BLUETOOTH, op, HalPhysicalOf(page), size, 0, 0, 0, nullptr));
}

static void *bt_page(void)
{
    /* The hypercall addresses this buffer through the physical map. */
    void *page = MmAllocateContiguousPages(PAGE_SIZE);
    if (page)
        memset(page, 0, sizeof(MimeBtList));
    return page;
}

/* S-1-5-80 followed by the SHA-1 words of the uppercase UTF-16LE name BTHSERV.
 * Check the current effective token even if somebody duplicated the file handle. */
static BOOLEAN service_caller(void)
{
    if (!SeAccessEnforced)
        return FALSE;
    static const ULONG sub[] = {80, 2586557155u, 168560303u, 1373426920u, 983201488u, 1499765686u};
    BYTE sid[SEP_SID_MAX];
    SepMakeSid(sid, 5, RTL_NUMBER_OF(sub), sub);
    PTOKEN token = SepReferenceEffectiveToken(PsCurrentThread());
    if (!token)
        return FALSE;
    BOOLEAN allowed = FALSE;
    SepLockTokens();
    if (!(token->Flags & TOKEN_LOWBOX) && !token->RestrictedCount)
        for (ULONG i = 1; i < token->GroupCount; i++) {
            const SEP_GROUP *group = &token->Groups[i];
            if ((group->Attributes & (SE_GROUP_ENABLED | SE_GROUP_USE_FOR_DENY_ONLY)) == SE_GROUP_ENABLED &&
                SepSidEqual(group->Sid, sid)) {
                allowed = TRUE;
                break;
            }
        }
    SepUnlockTokens();
    ObDereferenceObject(token);
    return allowed;
}

static NTSTATUS radio_address(const UNICODE_STRING *name, ULONG64 *value)
{
    *value = 0;
    if (!name->Length)
        return STATUS_SUCCESS;
    if (name->Length != 13 * sizeof(WCHAR) || name->Buffer[0] != L'\\')
        return STATUS_OBJECT_NAME_NOT_FOUND;
    for (ULONG i = 1; i <= 12; i++) {
        WCHAR c = name->Buffer[i];
        ULONG digit;
        if (c >= L'0' && c <= L'9')
            digit = c - L'0';
        else if (c >= L'a' && c <= L'f')
            digit = c - L'a' + 10;
        else
            return STATUS_OBJECT_NAME_NOT_FOUND;
        *value = (*value << 4) | digit;
    }
    return *value ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND;
}

static NTSTATUS list_page(MimeBtList *page, unsigned op, ULONG limit)
{
    NTSTATUS status = bt_host(op, page, sizeof(*page));
    if (status == STATUS_NOT_SUPPORTED && page->adapter)
        return STATUS_DEVICE_NOT_CONNECTED;
    if (NT_SUCCESS(status) && (!page->generation || page->total > limit || page->offset > page->total ||
        page->count > MIME_BT_PAGE_RECORDS || page->count > page->total - page->offset ||
        (!page->count && page->offset < page->total)))
        return STATUS_IO_DEVICE_ERROR;
    return status;
}

static NTSTATUS device_list(ULONG64 adapter, MimeBtList *page, BYTE *out, ULONG size, ULONG_PTR *transferred)
{
    page->adapter = adapter;
    NTSTATUS status = list_page(page, MIME_BT_LIST_DEVICES, MIME_BT_MAX_DEVICES);
    if (!NT_SUCCESS(status))
        return status;
    ULONG count = page->total;
    memcpy(out, &count, sizeof(count));
    *transferred = sizeof(count);
    if (count > (size - sizeof(count)) / sizeof(MimeBtDevice))
        return STATUS_BUFFER_OVERFLOW;
    ULONG offset = 0;
    for (;;) {
        memcpy(out + sizeof(count) + offset * sizeof(MimeBtDevice), page->devices,
               page->count * sizeof(MimeBtDevice));
        offset += page->count;
        if (offset == count)
            break;
        page->offset = offset;
        status = list_page(page, MIME_BT_LIST_DEVICES, MIME_BT_MAX_DEVICES);
        if (!NT_SUCCESS(status))
            return status;
        if (page->offset != offset || page->total != count)
            return STATUS_IO_DEVICE_ERROR;
    }
    *transferred += count * sizeof(MimeBtDevice);
    return STATUS_SUCCESS;
}

static NTSTATUS run_control(PFILE_OBJECT file, MimeBtControl *page)
{
    if (page->op < MIME_BT_INQUIRY || page->op >= MIME_BT_CLOSE || page->job)
        return STATUS_INVALID_PARAMETER;
    ULONG64 job = (ULONG_PTR)file->FsContext2;
    if (page->op <= MIME_BT_DISCONNECT ? job != 0 : job == 0)
        return STATUS_INVALID_PARAMETER;
    page->job = job;
    NTSTATUS status = bt_host(page->op, page, sizeof(*page));
    if (page->op <= MIME_BT_DISCONNECT && NT_SUCCESS(status)) {
        if (!page->job)
            return STATUS_IO_DEVICE_ERROR;
        file->FsContext2 = (void *)(ULONG_PTR)page->job;
    }
    page->job = 0;
    return status;
}

static NTSTATUS control_request(PIO_STACK_LOCATION stack, BYTE *buffer, ULONG_PTR *transferred)
{
    ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
    ULONG in = stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG out = stack->Parameters.DeviceIoControl.OutputBufferLength;
    PFILE_OBJECT file = stack->FileObject;
    ULONG64 adapter = (ULONG_PTR)file->FsContext;
    if (code == MIME_BT_IOCTL_ADDRESS && adapter && !in && out == sizeof(adapter)) {
        memcpy(buffer, &adapter, sizeof(adapter));
        *transferred = sizeof(adapter);
        return STATUS_SUCCESS;
    }
    if (code == MIME_BT_IOCTL_CONTROL && !service_caller())
        return STATUS_ACCESS_DENIED;
    if (!((code == MIME_BT_IOCTL_RADIOS && !adapter && in == sizeof(MimeBtList) && out == in) ||
           (code == MIME_BT_IOCTL_CONTROL && !adapter && in == sizeof(MimeBtControl) && out == in) ||
           (code == BT_DEVICE_INFO && adapter && !in && out >= sizeof(ULONG)) ||
           (code == BT_LOCAL_INFO && adapter && !in && out == sizeof(MimeBtRadio))))
        return STATUS_INVALID_DEVICE_REQUEST;
    MimeBtList *page = bt_page();
    if (!page)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status;
    if (code == MIME_BT_IOCTL_CONTROL) {
        memcpy(page, buffer, in);
        status = run_control(file, (MimeBtControl *)page);
        if (NT_SUCCESS(status)) {
            memcpy(buffer, page, out);
            *transferred = out;
        }
    } else if (code == MIME_BT_IOCTL_RADIOS) {
        memcpy(page, buffer, in);
        if (page->adapter)
            status = STATUS_INVALID_PARAMETER;
        else
            status = list_page(page, MIME_BT_LIST_RADIOS, MIME_BT_MAX_RADIOS);
        if (NT_SUCCESS(status)) {
            memcpy(buffer, page, out);
            *transferred = out;
        }
    } else if (code == BT_LOCAL_INFO) {
        page->adapter = adapter;
        status = list_page(page, MIME_BT_LIST_RADIOS, MIME_BT_MAX_RADIOS);
        if (NT_SUCCESS(status)) {
            if (page->count != 1 || page->devices[0].address != adapter)
                status = STATUS_DEVICE_NOT_CONNECTED;
            else {
                MimeBtRadio reply = {.device = page->devices[0]};
                memcpy(buffer, &reply, sizeof(reply));
                *transferred = sizeof(reply);
            }
        }
    } else
        status = device_list(adapter, page, buffer, out, transferred);
    MmFreeContiguousPages(page, PAGE_SIZE);
    return status;
}

static NTSTATUS NTAPI bt_request(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    PFILE_OBJECT file = stack->FileObject;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR transferred = 0;
    if (stack->MajorFunction == IRP_MJ_CREATE) {
        ULONG64 adapter;
        status = radio_address(&file->FileName, &adapter);
        if (NT_SUCCESS(status) && !adapter && file->WriteAccess && !service_caller())
            status = STATUS_ACCESS_DENIED;
        if (NT_SUCCESS(status)) {
            file->FsContext = (void *)(ULONG_PTR)adapter;
            transferred = FILE_OPENED;
        }
    } else if (stack->MajorFunction == IRP_MJ_DEVICE_CONTROL)
        status = control_request(stack, irp->AssociatedIrp.SystemBuffer, &transferred);
    else if ((stack->MajorFunction == IRP_MJ_CLEANUP || stack->MajorFunction == IRP_MJ_CLOSE) && file->FsContext2) {
        ULONG64 job = (ULONG_PTR)file->FsContext2;
        file->FsContext2 = nullptr;
        HalHypercallUnlocked(MIME_HC_BLUETOOTH, MIME_BT_CLOSE, job, 0, 0, 0, 0, nullptr);
    }
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = transferred;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS NTAPI bt_entry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    driver->MajorFunction[IRP_MJ_CREATE] = bt_request;
    driver->MajorFunction[IRP_MJ_CLEANUP] = bt_request;
    driver->MajorFunction[IRP_MJ_CLOSE] = bt_request;
    driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = bt_request;
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\MimeBluetooth");
    PDEVICE_OBJECT device;
    NTSTATUS status = IoCreateDevice(driver, 0, &name, 0x41 /* FILE_DEVICE_BLUETOOTH */, 0, FALSE, &device);
    if (NT_SUCCESS(status)) {
        device->Flags |= DO_BUFFERED_IO;
        device->Flags &= ~DO_DEVICE_INITIALIZING;
    }
    return status;
}

void IopInitializeBluetooth(void)
{
    if (NT_SUCCESS(IoCreateDriver(L"\\Driver\\MimeBluetooth", bt_entry, nullptr)))
        ObCreateSymbolicLink(L"\\GLOBAL??\\MimeBluetooth", L"\\Device\\MimeBluetooth");
}
