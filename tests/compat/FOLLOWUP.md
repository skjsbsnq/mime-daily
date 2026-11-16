# Follow-up compatibility regressions

This suite accompanies the changes after PR #3. The earlier installer, NUL,
MEM_RESET, RSA, ACL, CopyFile, registry-handle and ILCreateFromPath patches and
their tests remain in that submission and are deliberately not repeated here.
Build Mime using CONTRIBUTING.md, then compile the console checks:

```sh
python3 -I tests/compat/run-followup.py --build /absolute/path/to/build
```

The default command only builds x64/x86 PE programs. UMS discovery is x64-only.
The checks cover directory creation and attribute aliases, window visibility,
DPI defaults, module/debug snapshots, local device identities, TCP6 tables,
unsupported driver/WCT/IME operations, composite monikers, network connection
enumeration, DWM ordinals, DrawText measurement and tooltip fonts.

On Linux, optional `--run --mime /absolute/path/to/mime` runs the PEs and writes
per-test logs and `results.json`. It refuses to run while a `mime-vmm` exists,
checks again after compilation, and never stops or replaces an existing VM.
The executable's usual XDG settings select the drive. A VM started for the tests
is left running; inspect it before shutting it down yourself. Do not run another
Mime executable concurrently. Tests create their own temporary files/windows.

`hard-error.c` documents unresolved behavior and is excluded by default. Add
`--include-known-failures` to compile/run it: the local baseline still fails its
x64 inaccessible-array check and cannot find the x86 export. A failure remains
a failure in the output and exit status. This PR's hard-error changes register
the existing service and capture 32-bit arguments; they do not finish that API.

## Host sanitizer checks

These do not start a VM:

```sh
python3 -I tests/compat/run-path-alias.py
python3 -I tests/compat/run-tls-post-handshake.py --output /absolute/path/to/tls-tests
python3 -I tests/compat/run-smbios-layout.py --output /absolute/path/to/smbios-tests
clang -std=c23 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I third_party/khronos tests/compat/vulkan-buffer-dispatch.c -pthread \
  -o /absolute/path/to/vulkan-buffer-dispatch
/absolute/path/to/vulkan-buffer-dispatch
```

The TLS and SMBIOS harnesses extract production functions with synthetic inputs;
Vulkan dispatch uses distinct fake driver callbacks. These check specific state,
layout and dispatch contracts, not full cryptography or GPU-driver correctness.

## Separate integrations and limitations

- Folder navigation: [folder-selection.md](folder-selection.md) and
  `run-folder-selection.py` build 12 COM/UI cases per ABI. The executable sends
  window messages only to its own process; it does not control a user application.
- DWM/legacy DXGI alpha: [dwm-legacy-alpha.md](dwm-legacy-alpha.md). Requires actual
  host screenshots; a successful present alone does not establish visual output.
- Panel lifecycle: [panel-lifecycle.md](panel-lifecycle.md). This regression is new,
  but the old host-side repair is already in upstream main and is not repeated.
- Public AIA: [aia-chain.md](aia-chain.md); its separate runner uses explicit
  network/cache inputs. Fixtures contain public certificates and no private key.
- Multi-GPU: [tls-buffer-regressions.md](tls-buffer-regressions.md). Two real GPUs
  are required; lacking the second is not a pass.
- Host path identity: [path-alias.md](path-alias.md). The test creates a temporary
  symlink fixture and does not relocate a user's drive.
- SMBIOS: [smbios-layout.md](smbios-layout.md).

These are Mime-side regressions, not certified native-Windows conformance tests.
Unsupported APIs return explicit failure rather than inventing successful
installation, Internet classification, wait chains, ICMP replies or UMS workers.
Composite moniker payloads retain Mime's existing encoding; native Windows
byte-for-byte persistence interoperability is not claimed.

AutoCAD was used locally to confirm dynamic-input prompts, two coordinate fields
and a first numeric character without mouse movement. Short values can still be
clipped after Tab-locking, and sub-100ms refresh latency was not measured. The
patch series does not claim to resolve all application crashes or black screens.
