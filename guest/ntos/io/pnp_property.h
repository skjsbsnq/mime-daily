/*
 * how DEVICE_REGISTRY_PROPERTY ordinals are answered, shared by pnp.c and the host regression (which builds with
 * 16-bit wchar_t to match the kernel). the ordinals themselves come from wdm.h; this is the only place pnp.c maps
 * them to an answer, so a shifted number cannot silently read another property.
 */
#ifndef MIME_PNP_PROPERTY_H
#define MIME_PNP_PROPERTY_H

#include <mime/device_property.h>

typedef enum IOP_PNP_PROPERTY_KIND {
    IopPnpPropertyUnsupported = 0,
    IopPnpPropertyRegistryString, /* one value under the device's Enum key */
    IopPnpPropertyPhysicalDeviceObjectName,
    IopPnpPropertyBusTypeGuid,
    IopPnpPropertyLegacyBusType,
    IopPnpPropertyBusNumber,
    IopPnpPropertyEnumeratorName,
    IopPnpPropertyAddress,
    IopPnpPropertyUINumber,
    IopPnpPropertyInstallState,
    IopPnpPropertyRemovalPolicy,
} IOP_PNP_PROPERTY_KIND;

static inline IOP_PNP_PROPERTY_KIND IopPnpPropertyKind(unsigned int property)
{
    switch (property) {
    case DevicePropertyDeviceDescription:
    case DevicePropertyHardwareID:
    case DevicePropertyCompatibleIDs:
    case DevicePropertyClassName:
    case DevicePropertyClassGuid:
    case DevicePropertyDriverKeyName:
    case DevicePropertyManufacturer:
    case DevicePropertyFriendlyName:
    case DevicePropertyLocationInformation:
    case DevicePropertyContainerID:
        return IopPnpPropertyRegistryString;
    case DevicePropertyPhysicalDeviceObjectName:
        return IopPnpPropertyPhysicalDeviceObjectName;
    case DevicePropertyBusTypeGuid:
        return IopPnpPropertyBusTypeGuid;
    case DevicePropertyLegacyBusType:
        return IopPnpPropertyLegacyBusType;
    case DevicePropertyBusNumber:
        return IopPnpPropertyBusNumber;
    case DevicePropertyEnumeratorName:
        return IopPnpPropertyEnumeratorName;
    case DevicePropertyAddress:
        return IopPnpPropertyAddress;
    case DevicePropertyUINumber:
        return IopPnpPropertyUINumber;
    case DevicePropertyInstallState:
        return IopPnpPropertyInstallState;
    case DevicePropertyRemovalPolicy:
        return IopPnpPropertyRemovalPolicy;
    default:
        return IopPnpPropertyUnsupported;
    }
}

typedef unsigned short IOP_PNP_WCHAR;

/* the Enum value behind IopPnpPropertyRegistryString, or null for every other kind. */
static inline const IOP_PNP_WCHAR *IopPnpRegistryPropertyValue(unsigned int property)
{
    switch (property) {
    case DevicePropertyDeviceDescription:
        return (const IOP_PNP_WCHAR *)L"DeviceDesc";
    case DevicePropertyHardwareID:
        return (const IOP_PNP_WCHAR *)L"HardwareID";
    case DevicePropertyCompatibleIDs:
        return (const IOP_PNP_WCHAR *)L"CompatibleIDs";
    case DevicePropertyClassName:
        return (const IOP_PNP_WCHAR *)L"Class";
    case DevicePropertyClassGuid:
        return (const IOP_PNP_WCHAR *)L"ClassGUID";
    case DevicePropertyDriverKeyName:
        return (const IOP_PNP_WCHAR *)L"Driver";
    case DevicePropertyManufacturer:
        return (const IOP_PNP_WCHAR *)L"Mfg";
    case DevicePropertyFriendlyName:
        return (const IOP_PNP_WCHAR *)L"FriendlyName";
    case DevicePropertyLocationInformation:
        return (const IOP_PNP_WCHAR *)L"LocationInformation";
    case DevicePropertyContainerID:
        return (const IOP_PNP_WCHAR *)L"ContainerID";
    default:
        return nullptr;
    }
}

#endif
