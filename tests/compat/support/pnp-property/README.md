# Kernel device-property fixture

`build.sh <candidate-build> <output>` links `MimePnpPropertyTest.sys` and x64/x86 clients
against the candidate's import libraries.

The driver asserts the `IoGetDeviceProperty` contract in `DriverEntry`: every
`DEVICE_REGISTRY_PROPERTY` ordinal is checked against a distinct value from its own
source (the device's Enum key, the PDO object name, the bus, or the integer defaults),
and the buffer-sizing and unsupported-property statuses are checked. A failure returns
`STATUS_UNSUCCESSFUL` from `DriverEntry` and logs the failing step with `DbgPrint`.

The clients expect `MimePnpPropertyTest.sys` at
`\SystemRoot\System32\drivers\MimePnpPropertyTest.sys` and need an account allowed to
load drivers. A production Mime image admits only the drivers in its ROM authorization
list, so for an acceptance run build a private kernel that also adds this driver to the
ROM targets and to `ci_rom.c`'s driver list. The client creates and removes a temporary
demand-start service and a temporary `Enum\PCI\VEN_FFFF&DEV_FFF0...` key.
