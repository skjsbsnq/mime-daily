/* Host check: DEVICE_REGISTRY_PROPERTY ordinals map to the right kind and Enum value. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>

#include "../../guest/ntos/io/pnp_property.h"

static int ascii_equals(const IOP_PNP_WCHAR *wide, const char *ascii)
{
    for (; *ascii; ascii++, wide++)
        if (*wide != (unsigned char)*ascii)
            return 0;
    return *wide == 0;
}

static void expect_registry(unsigned int property, const char *value)
{
    assert(IopPnpPropertyKind(property) == IopPnpPropertyRegistryString);
    assert(ascii_equals(IopPnpRegistryPropertyValue(property), value));
}

static void expect_kind(unsigned int property, IOP_PNP_PROPERTY_KIND kind)
{
    assert(IopPnpPropertyKind(property) == kind);
    assert(IopPnpRegistryPropertyValue(property) == nullptr);
}

int main(void)
{
    /* the header's wide literals must be 16-bit, as the kernel's WCHAR is. */
    assert(sizeof(L"A") == 2 * sizeof(IOP_PNP_WCHAR));

    /* every ordinal, in the order of wdm.h's DEVICE_REGISTRY_PROPERTY. */
    expect_registry(0, "DeviceDesc");
    expect_registry(1, "HardwareID");
    expect_registry(2, "CompatibleIDs");
    expect_kind(3, IopPnpPropertyUnsupported); /* BootConfiguration */
    expect_kind(4, IopPnpPropertyUnsupported); /* BootConfigurationTranslated; not Service */
    expect_registry(5, "Class");
    expect_registry(6, "ClassGUID");
    expect_registry(7, "Driver");
    expect_registry(8, "Mfg");
    expect_registry(9, "FriendlyName");
    expect_registry(10, "LocationInformation");
    expect_kind(11, IopPnpPropertyPhysicalDeviceObjectName);
    expect_kind(12, IopPnpPropertyBusTypeGuid);
    expect_kind(13, IopPnpPropertyLegacyBusType);
    expect_kind(14, IopPnpPropertyBusNumber);
    expect_kind(15, IopPnpPropertyEnumeratorName);
    expect_kind(16, IopPnpPropertyAddress);
    expect_kind(17, IopPnpPropertyUINumber);
    expect_kind(18, IopPnpPropertyInstallState);
    expect_kind(19, IopPnpPropertyRemovalPolicy);
    expect_kind(20, IopPnpPropertyUnsupported); /* ResourceRequirements */
    expect_kind(21, IopPnpPropertyUnsupported); /* AllocatedResources */
    expect_registry(22, "ContainerID");

    /* the old code masked the property to 12 bits; nothing outside the enumeration is a property. */
    expect_kind(23, IopPnpPropertyUnsupported);
    expect_kind(0x1000, IopPnpPropertyUnsupported);
    expect_kind(0xFFFFFFFFu, IopPnpPropertyUnsupported);
    puts("b2-pnp-property-host: PASS");
    return 0;
}
