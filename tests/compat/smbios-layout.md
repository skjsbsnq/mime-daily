# SMBIOS serialization and firmware API regression

The formatted section of each SMBIOS structure precedes its string set. Header Length covers only formatted fields, and string indices refer to the trailing NUL-terminated strings. An empty string set has two NUL bytes. RawSMBIOSData has an 8-byte prefix; C structure tail padding is not returned.

`run-smbios-layout.py --output DIR` extracts the production builder from `guest/ntos/ex/sysinfo.c`, compiles it with ASan/UBSan, and tests synthetic fixtures. It checks exact formatted lengths, complete traversal, string references, original UUID byte-order conversion, memory size units/extended-size offsets, empty and long strings, every insufficient builder capacity, excessive string count, and oversized formatted sections. It does not start a VM or use real identifiers.

`smbios-layout.c` runs through GetSystemFirmwareTable and EnumSystemFirmwareTables in x64/x86 guests. It checks size queries, undersized-buffer required sizes without modifying the caller's output, buffer guards, the 8-byte raw prefix, exact formatted lengths, bounded string indices/traversal, and invalid provider/table rejection. No actual UUID, MAC, serial, or firmware string is printed.

The older serializer wrote strings inline and counted them in Header Length. It also misplaced memory/TPM fields and returned three padding bytes after RawSMBIOSData. The regression must fail on that baseline. Preserving the boot information's existing identity is essential: this is a layout/API-contract fix, not an identity override or a workaround for application checks.

These tests are not proof of successful device registration, application network access, or long-term application stability.
