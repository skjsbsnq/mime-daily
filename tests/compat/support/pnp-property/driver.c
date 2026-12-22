/*
 * Kernel regression for IoGetDeviceProperty: a temporary PnP node with a distinct value for every Enum property,
 * values for the bus and integer properties, and the documented buffer sizing and error contracts.
 */
#include <mime/ddk.h>
#include <mime/ntrtl.h>

#define MIME_KERNEL_PNP
#include <mime/pnp.h>

NTKERNELAPI NTSTATUS NTAPI ZwSetValueKey(HANDLE key, PUNICODE_STRING name, ULONG title_index, ULONG type, PVOID data,
                                         ULONG size);

#define TEST_INSTANCE L"PCI\\VEN_FFFF&DEV_FFF0&SUBSYS_00000000&REV_00\\MimePnpPropertyTest"
#define TEST_DEVICE L"\\Device\\MimePnpPropertyTest"
#define TEST_ENUM_KEY L"\\Registry\\Machine\\System\\CurrentControlSet\\Enum\\" TEST_INSTANCE

#define REG_SZ_TYPE 1
#define REG_DWORD_TYPE 4
#define KEY_SET_VALUE_BIT 0x0002

static const WCHAR device_desc[] = L"PnpProp DeviceDesc";
static const WCHAR hardware_ids[] = L"PNPPROP\\HW1\0PNPPROP\\HW2\0";
static const WCHAR compatible_ids[] = L"PNPPROP\\C1\0PNPPROP\\C2\0";
static const WCHAR class_name[] = L"PnpPropClass";
static const WCHAR class_guid[] = L"{11111111-2222-3333-4444-555555555555}";
static const WCHAR driver_key[] = L"PnpPropDriverKey";
static const WCHAR manufacturer[] = L"PnpProp Manufacturer";
static const WCHAR friendly_name[] = L"PnpProp FriendlyName";
static const WCHAR location[] = L"PnpProp Location";
static const WCHAR service_name[] = L"PnpPropService";
static const WCHAR container_id[] = L"{12345678-1234-1234-1234-123456789abc}";
static const WCHAR device_name[] = L"\\Device\\MimePnpPropertyTest";
static const WCHAR enumerator_name[] = L"PCI";

static const GUID test_interface = {0x8a33d4e1, 0x5e7c, 0x4c1a, {0x9b, 0x2f, 0x6d, 0x3e, 0x71, 0x84, 0xc5, 0x19}};
static const GUID pci_bus_guid = {
    0xc8ebdfb0, 0xb510, 0x11d0, {0x80, 0xe5, 0x00, 0xa0, 0xc9, 0x25, 0x42, 0xe3}};

static ULONG multi_size(const WCHAR *value)
{
    ULONG chars = 0;
    while (value[chars] || value[chars + 1])
        chars++;
    return (chars + 2) * sizeof(WCHAR);
}

static BOOLEAN same_bytes(const void *a, const void *b, ULONG bytes)
{
    const UCHAR *x = a, *y = b;
    for (ULONG i = 0; i < bytes; i++)
        if (x[i] != y[i])
            return FALSE;
    return TRUE;
}

static BOOLEAN set_enum_value(PCWSTR name, ULONG type, const void *data, ULONG bytes)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(TEST_ENUM_KEY);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, nullptr, nullptr);
    HANDLE key = nullptr;
    NTSTATUS status = ZwOpenKey(&key, KEY_SET_VALUE_BIT, &attributes);
    if (!NT_SUCCESS(status))
        return FALSE;
    UNICODE_STRING value_name;
    RtlInitUnicodeString(&value_name, name);
    status = ZwSetValueKey(key, &value_name, 0, type, (PVOID)data, bytes);
    ZwClose(key);
    return NT_SUCCESS(status);
}

static BOOLEAN expect_string(PDEVICE_OBJECT device, DEVICE_REGISTRY_PROPERTY property, const WCHAR *want, ULONG bytes,
                             ULONG step)
{
    WCHAR buffer[256] = {};
    ULONG result = 0;
    NTSTATUS status = IoGetDeviceProperty(device, property, sizeof(buffer), buffer, &result);
    if (status != STATUS_SUCCESS || result != bytes || bytes > sizeof(buffer) ||
        !same_bytes(buffer, want, bytes)) {
        DbgPrint("MimePnpPropertyTest step %u property %u: status %08x result %u want %u\n", step,
                 (unsigned)property, status, result, bytes);
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN expect_ulong(PDEVICE_OBJECT device, DEVICE_REGISTRY_PROPERTY property, ULONG want, ULONG step)
{
    ULONG got = 0, result = 0;
    NTSTATUS status = IoGetDeviceProperty(device, property, sizeof(got), &got, &result);
    if (status != STATUS_SUCCESS || result != sizeof(got) || got != want) {
        DbgPrint("MimePnpPropertyTest step %u property %u: status %08x result %u got %u want %u\n", step,
                 (unsigned)property, status, result, got, want);
        return FALSE;
    }
    ULONG sentinel[2] = {0xa5a5a5a5u, 0xa5a5a5a5u};
    result = 0;
    status = IoGetDeviceProperty(device, property, sizeof(got) - 1, sentinel, &result);
    if (status != STATUS_BUFFER_TOO_SMALL || result != sizeof(got) || sentinel[0] != 0xa5a5a5a5u ||
        sentinel[1] != 0xa5a5a5a5u) {
        DbgPrint("MimePnpPropertyTest step %u property %u short buffer: %08x %u\n", step, (unsigned)property, status,
                 result);
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN property_contract(PDEVICE_OBJECT device, PDRIVER_OBJECT driver)
{
    WCHAR small[2] = {(WCHAR)0xa5a5, (WCHAR)0xa5a5};
    ULONG need = 0;

    NTSTATUS status = IoGetDeviceProperty(device, DevicePropertyDeviceDescription, 0, nullptr, &need);
    if (status != STATUS_BUFFER_TOO_SMALL || need != sizeof(device_desc)) {
        DbgPrint("MimePnpPropertyTest size query: %08x %u\n", status, need);
        return FALSE;
    }
    status = IoGetDeviceProperty(device, DevicePropertyDeviceDescription, sizeof(small), small, &need);
    if (status != STATUS_BUFFER_TOO_SMALL || need != sizeof(device_desc) || small[0] != (WCHAR)0xa5a5 ||
        small[1] != (WCHAR)0xa5a5) {
        DbgPrint("MimePnpPropertyTest short string: %08x %u\n", status, need);
        return FALSE;
    }

    if (!expect_string(device, DevicePropertyDeviceDescription, device_desc, sizeof(device_desc), 1) ||
        !expect_string(device, DevicePropertyHardwareID, hardware_ids, multi_size(hardware_ids), 2) ||
        !expect_string(device, DevicePropertyCompatibleIDs, compatible_ids, multi_size(compatible_ids), 3) ||
        !expect_string(device, DevicePropertyClassName, class_name, sizeof(class_name), 4) ||
        !expect_string(device, DevicePropertyClassGuid, class_guid, sizeof(class_guid), 5) ||
        !expect_string(device, DevicePropertyDriverKeyName, driver_key, sizeof(driver_key), 6) ||
        !expect_string(device, DevicePropertyManufacturer, manufacturer, sizeof(manufacturer), 7) ||
        !expect_string(device, DevicePropertyFriendlyName, friendly_name, sizeof(friendly_name), 8) ||
        !expect_string(device, DevicePropertyLocationInformation, location, sizeof(location), 9) ||
        !expect_string(device, DevicePropertyContainerID, container_id, sizeof(container_id), 10))
        return FALSE;
    if (!expect_string(device, DevicePropertyPhysicalDeviceObjectName, device_name, sizeof(device_name), 11))
        return FALSE;

    GUID got_guid = {};
    ULONG result = 0;
    status = IoGetDeviceProperty(device, DevicePropertyBusTypeGuid, sizeof(got_guid), &got_guid, &result);
    if (status != STATUS_SUCCESS || result != sizeof(got_guid) || !same_bytes(&got_guid, &pci_bus_guid, sizeof(GUID))) {
        DbgPrint("MimePnpPropertyTest bus type guid: %08x %u\n", status, result);
        return FALSE;
    }
    result = 0;
    status = IoGetDeviceProperty(device, DevicePropertyBusTypeGuid, sizeof(got_guid) - 1, &got_guid, &result);
    if (status != STATUS_BUFFER_TOO_SMALL || result != sizeof(got_guid)) {
        DbgPrint("MimePnpPropertyTest short guid: %08x %u\n", status, result);
        return FALSE;
    }

    if (!expect_ulong(device, DevicePropertyLegacyBusType, 5, 12) ||
        !expect_ulong(device, DevicePropertyBusNumber, 7, 13) ||
        !expect_string(device, DevicePropertyEnumeratorName, enumerator_name, sizeof(enumerator_name), 14) ||
        !expect_ulong(device, DevicePropertyAddress, 0x001f0004u, 15) ||
        !expect_ulong(device, DevicePropertyUINumber, 42, 16) ||
        !expect_ulong(device, DevicePropertyInstallState, 0, 17) ||
        !expect_ulong(device, DevicePropertyRemovalPolicy, 0, 18))
        return FALSE;

    static const ULONG unsupported[] = {
        DevicePropertyBootConfiguration, DevicePropertyBootConfigurationTranslated,
        DevicePropertyResourceRequirements, DevicePropertyAllocatedResources, 23, 0x1000, 0xFFFFFFFFu,
    };
    for (ULONG i = 0; i < RTL_NUMBER_OF(unsupported); i++) {
        result = 0x11223344;
        status = IoGetDeviceProperty(device, (DEVICE_REGISTRY_PROPERTY)unsupported[i], sizeof(got_guid), &got_guid,
                                     &result);
        if (status != STATUS_INVALID_PARAMETER_2 || result != 0) {
            DbgPrint("MimePnpPropertyTest unsupported property %u: %08x result %u\n", unsupported[i], status, result);
            return FALSE;
        }
    }

    result = 0;
    status = IoGetDeviceProperty(nullptr, DevicePropertyDeviceDescription, sizeof(small), small, &result);
    if (status != STATUS_INVALID_DEVICE_REQUEST || result != 0) {
        DbgPrint("MimePnpPropertyTest null device: %08x result %u\n", status, result);
        return FALSE;
    }
    PDEVICE_OBJECT orphan = nullptr;
    UNICODE_STRING orphan_name;
    RtlInitUnicodeString(&orphan_name, L"\\Device\\MimePnpPropertyOrphan");
    status = IoCreateDevice(driver, 0, &orphan_name, FILE_DEVICE_UNKNOWN, 0, FALSE, &orphan);
    if (!NT_SUCCESS(status))
        return FALSE;
    WCHAR buffer[8] = {};
    result = 0x11223344;
    status = IoGetDeviceProperty(orphan, DevicePropertyDeviceDescription, sizeof(buffer), buffer, &result);
    IoDeleteDevice(orphan);
    if (status != STATUS_INVALID_DEVICE_REQUEST || result != 0) {
        DbgPrint("MimePnpPropertyTest unbound device: %08x result %u\n", status, result);
        return FALSE;
    }
    return TRUE;
}

static void NTAPI unload(PDRIVER_OBJECT driver)
{
    (void)driver;
    DbgPrint("Mime pnp property contract driver unloaded\n");
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry_path)
{
    (void)registry_path;
    MIME_DEVICE_PROPERTIES props = {
        .DeviceDesc = device_desc,
        .HardwareIds = hardware_ids,
        .CompatibleIds = compatible_ids,
        .Class = class_name,
        .ClassGuid = class_guid,
        .Manufacturer = manufacturer,
        .Service = service_name,
        .Location = location,
        .ContainerId = container_id,
        .FriendlyName = friendly_name,
    };
    NTSTATUS status = MimePnpAddDevice(TEST_INSTANCE, nullptr, &props);
    if (!NT_SUCCESS(status)) {
        DbgPrint("MimePnpPropertyTest add device: %08x\n", status);
        return status;
    }
    ULONG bus_number = 7, address = 0x001f0004u, ui_number = 42;
    if (!set_enum_value(L"Driver", REG_SZ_TYPE, driver_key, sizeof(driver_key)) ||
        !set_enum_value(L"BusNumber", REG_DWORD_TYPE, &bus_number, sizeof(bus_number)) ||
        !set_enum_value(L"Address", REG_DWORD_TYPE, &address, sizeof(address)) ||
        !set_enum_value(L"UINumber", REG_DWORD_TYPE, &ui_number, sizeof(ui_number))) {
        DbgPrint("MimePnpPropertyTest cannot write Enum values\n");
        MimePnpRemoveDevice(TEST_INSTANCE);
        return STATUS_UNSUCCESSFUL;
    }
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, TEST_DEVICE);
    PDEVICE_OBJECT device = nullptr;
    status = IoCreateDevice(driver, 0, &name, FILE_DEVICE_UNKNOWN, 0, FALSE, &device);
    if (NT_SUCCESS(status))
        status = MimePnpAddInterface(TEST_INSTANCE, &test_interface, TEST_DEVICE);
    BOOLEAN passed = NT_SUCCESS(status) && property_contract(device, driver);
    MimePnpRemoveDevice(TEST_INSTANCE);
    if (device)
        IoDeleteDevice(device);
    if (!passed) {
        DbgPrint("MimePnpPropertyTest failed\n");
        return STATUS_UNSUCCESSFUL;
    }
    driver->DriverUnload = unload;
    DbgPrint("Mime pnp property contract driver initialized\n");
    return STATUS_SUCCESS;
}
