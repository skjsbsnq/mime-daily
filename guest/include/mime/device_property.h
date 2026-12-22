/*
 * the device properties IoGetDeviceProperty takes, numbered as the wdm.h DEVICE_REGISTRY_PROPERTY enumeration.
 * the ordinals are part of the windows driver interface: a driver built for windows passes these numbers.
 */
#ifndef MIME_DEVICE_PROPERTY_H
#define MIME_DEVICE_PROPERTY_H

typedef enum _DEVICE_REGISTRY_PROPERTY {
    DevicePropertyDeviceDescription = 0,
    DevicePropertyHardwareID,
    DevicePropertyCompatibleIDs,
    DevicePropertyBootConfiguration,
    DevicePropertyBootConfigurationTranslated,
    DevicePropertyClassName,
    DevicePropertyClassGuid,
    DevicePropertyDriverKeyName,
    DevicePropertyManufacturer,
    DevicePropertyFriendlyName,
    DevicePropertyLocationInformation,
    DevicePropertyPhysicalDeviceObjectName,
    DevicePropertyBusTypeGuid,
    DevicePropertyLegacyBusType,
    DevicePropertyBusNumber,
    DevicePropertyEnumeratorName,
    DevicePropertyAddress,
    DevicePropertyUINumber,
    DevicePropertyInstallState,
    DevicePropertyRemovalPolicy,
    DevicePropertyResourceRequirements,
    DevicePropertyAllocatedResources,
    DevicePropertyContainerID
} DEVICE_REGISTRY_PROPERTY;

static_assert(DevicePropertyDeviceDescription == 0, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyClassName == 5, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyClassGuid == 6, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyDriverKeyName == 7, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyPhysicalDeviceObjectName == 11, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyBusTypeGuid == 12, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyLegacyBusType == 13, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyBusNumber == 14, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyEnumeratorName == 15, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyAddress == 16, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyUINumber == 17, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyInstallState == 18, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyRemovalPolicy == 19, "DEVICE_REGISTRY_PROPERTY");
static_assert(DevicePropertyContainerID == 22, "DEVICE_REGISTRY_PROPERTY");

#endif
