# Independent compatibility regressions

These tests exercise the generic Windows API fixes without Autodesk binaries, product keys, proprietary MSI fixtures, account credentials, or third-party application patches.

## Build and run the host-only test

Build Mime first using the repository's normal instructions. Build the default `all` target, not just `mime`: the tests also need import libraries such as `ktmw32`. The runner needs Python 3, Clang with C23 support, LLD, and OpenSSL.

```sh
python3 -I tests/compat/run.py --build build
```

This command:

1. Builds and runs the compound-file writer/reader regression under ASan and UBSan.
2. Generates an independent 2048-bit RSA test key and an OpenSSL reference signature under `build/compat-tests/`. The key material is disposable, owner-restricted test data; do not use it for any real identity or publish that directory.
3. Builds the API regressions for x64 and x86 using Mime's headers and generated import libraries.

It **does not start Mime or run the Windows programs** unless `--run` is explicitly supplied. All build products and generated key material stay outside the source tree when an out-of-tree build is used; the repository's default `/build/` directory is ignored.

## Optional file/folder dialog integration tests

See [folder-selection.md](folder-selection.md) for the independent x64/x86 COM/UI
regressions and the build-only `run-folder-selection.py` runner. They cover
folder-selection names across navigation/deselection, typed paths and ordinary
Save filenames; their window messages target only the test process, not user apps.

## Optional isolated runtime tests

Mime has one VM per host user. Calling a different build or data environment can replace an existing machine. The runner therefore refuses runtime testing when any `mime-vmm` is already running, and never stops or restarts a VM itself.

Prepare an isolated, usable C: drive and freeze the intended `mime` build as an executable named `mime`. Set isolated `XDG_DATA_HOME` and `XDG_STATE_HOME`, and any GPU configuration required by your host. Then, while no user VM is running:

```sh
XDG_DATA_HOME=/absolute/path/to/test-data XDG_STATE_HOME=/absolute/path/to/test-state python3 -I tests/compat/run.py --build /absolute/path/to/build --run --mime /absolute/path/to/frozen/mime
```

For GPU tests with a private `XDG_RUNTIME_DIR`, run the following from the Wayland session, before changing its runtime directory. The helper resolves the session's display socket first, then creates a private runtime directory for Mime. A relative `WAYLAND_DISPLAY` would otherwise point inside the empty directory. Without a native surface, checked presentation in `batch28-dcomp` keeps returning `S_FALSE` even when Vulkan device creation succeeds.

```sh
box=$(mktemp -d /tmp/mime-compat.XXXXXXXX)
export XDG_DATA_HOME="$box/data" XDG_STATE_HOME="$box/state"
export XDG_CONFIG_HOME="$box/config" XDG_CACHE_HOME="$box/cache"
tests/compat/with-private-runtime.sh "$box/runtime" \
    python3 -I tests/compat/run.py --build /absolute/path/to/build --output "$box/results" \
    --run --mime /absolute/path/to/frozen/mime
```

Use a short, fresh absolute runtime path so the Mime socket fits the Unix socket path limit. The helper leaves the directory available for the lifetime of the test VM.

The automatic runtime guard currently supports Linux. A test VM is left running after the suite; close it yourself only after checking that it has no user programs. Do not run the suite during an installation or while editing a document.

## Coverage

| Test | Coverage |
| --- | --- |
| `moniker-persistence.c` | Generic composite moniker save/load through OLE system-class activation, two and three flattened components, order/display-name preservation, size bounds, transactional truncated-load failure, and pointer-moniker persistence rejection. File/item payload encoding uses the existing Mime implementation; native Windows byte-level interoperability is not certified. |
| `cfb-write.c` | Red-black-tree color/black-height/reachability for 1–256 directory entries; zero, small, mini-stream-boundary and large-stream contents round-tripped through the reader. |
| `null-device.c` | Real NUL handle state, EOF/discard, device type, async completion, duplication/closing, access rights, exact-list inheritance and rejected handles, waits, protected close, and handle counts. |
| `memory-reset.c` | Pagefile-backed shared views, retained coherence and protections, reset/discard/undo, range rejection, disk-backed mapping rejection, and private-memory control cases. |
| `acl-paths.c` | Inherited DACLs through backslash, forward-slash, relative, trailing-separator and extended DOS names; protected empty DACLs must remain denying. |
| `section-bulk-write.c` | Bulk sequential writes into a private committed allocation and through two views of an anonymous SEC_COMMIT section: data integrity across the batched fault and prototype-prefault paths, and coherence between views. |
| `reserve-object.c` | NtAllocateReserveObject (type 0/1 and invalid arguments), NtSetIoCompletionEx posting into a reserve object, fallback to an ordinary packet while the reserve is in use, reuse after the packet is taken, wrong-type/invalid reserve rejection, and a queued packet surviving the reserve handle closing. |
| `acl-inherit-preserve.c` | Setting a protected DACL from a merged list keeps the inherited SYSTEM/Administrator ACEs and keeps restricted directories renamable; LookupAccountNameW resolves two-letter SDDL aliases (BU, AU, BA, SY) and rejects unknown or wrong-domain aliases. |
| `gdi-fast32-contract.c` | 32bpp StretchBlt SRCCOPY fast path: 1:1 memmove and fixed-point scaling match independent center-sampled source pixels with varied alpha bytes, offsets and rectangular clip regions. |
| `rsa-decode.c` | CryptDecodeObjectEx types 43/72, query/buffer/allocation modes, malformed/truncated DER rejection, BCrypt import, OpenSSL-signature equality and verification, tamper rejection, legacy type 19. |
| `crypt-key-wrap.c` | Ephemeral RSA-2048/AES-128 CryptoAPI SIMPLEBLOB size query, actual export and round trip; plaintext and wrapped exports of a non-exportable session key must be denied. No persistent container, application license or external fixtures. |
| `copyfile-sharing.c` | Copying an open shared-writable source; exclusive-source and destination-sharing rejection; destination contents and unique temporary-file cleanup. |
| `directory-create.c` | CREATE_NEW with BACKUP/POSIX/DIRECTORY flags creates a real directory through W/A entry points; child creation, existing-entry/data preservation, incomplete flags, other dispositions and missing-parent rejection. |
| `attribute-alias.c` | Warmed negative attribute probes followed by directory create/remove through trailing-separator aliases, opposite alias order, rename visibility, regular-file separation and root semantics; immediate results without sleeps. |
| `debug-breakin.c` | Unsuffixed DbgUiRemoteBreakin export, unused context, non-returning worker-thread exit with STATUS_SUCCESS, and a real breakpoint observed only with a synthetic BeingDebugged flag; does not claim debugger attachment/debug-object support. |
| `ime-description.c` | A/W description exports, actual enumerated/current HKLs and absent/invalid IMEs, NULL queries, zero/one-unit capacity and output guards. Mime has no native Windows IME description provider: tests verify honest zero/no-description results, not full IME support or native-Windows conformance. |
| `hard-error.c` | Registered no-listener hard-error reporting, real Unicode/integer parameters in x64/x86 layouts, invalid/guard-page/read-only pointers, malformed strings, count/option bounds and shutdown privilege rejection. No hard-error UI or shutdown is simulated; callers receive ResponseReturnToCaller. |
| `device-id-ex.c` | cfgmgr32/setupapi forwarded A/W Ex exports, real local DEVINST identity, ID length/terminator bounds and guards, reserved flags, invalid handles and explicit unsupported remote-machine queries. |
| `loaded-modules.c` | ANSI/Unicode Ex/64 exports, real main-image address/size, nonempty names, real process handles, early callback stop, invalid inputs, recursive enumeration with load/unload and repeated lifetime. Remote process and native Windows naming conformance require further comparison. |
| `query-debug-buffer.c` | Owned VM query-buffer allocation/release, ABI layout, real current-process loader snapshot, bounds/atomic failures, parameter/unsupported-flags rejection, writable-header ownership isolation and repeated lifecycle. Remote/event-pair/heap/lock/backtrace queries explicitly remain unsupported. |
| `adapter-device-name.c` | Actual win32k display name resolves to the same DXGI/KMT LUID and memory information; unknown/null names fail without altering outputs; case folding and adapter reference closure. Arbitrary unregistered PnP links are not claimed to work. |
| `iphlpapi-startup.c` | Real IPv4/IPv6 loopback connections and TCP6 basic/extended table layout, ordering, buffer guards and visible connections; eight startup exports; EStats explicitly unsupported; ICMP endpoint is real if host permits it, but echo remains explicitly unsupported without fictional replies. |
| `wlan-interface.c` | Open and close WLAN clients, confirm interface identifiers and Wi-Fi link state match IP Helper, and reject queries for nonexistent links or location-sensitive association metadata. Optional argument: absolute path to a candidate WLAN DLL. |
| `optional-network-exports.c` | Legacy IP Helper mutation remains explicitly unsupported; qWAVE exports resolve, create and close handles, assign flow IDs, keep unsupported queries non-mutating and reject stale handles after re-opening. |
| `u1-winevent-contract.c` | WinEvent argument validation, skip-own-process, unhooking, source and callback thread identity, and an independent provider process delivering 512 ordered notifications then a UIA property change. |
| `u2-fallback-host.py` | Linux ASan/UBSan fault injection for volume identity, reverse lookup, enumeration and SchRandom failure propagation. Runs production functions with stubbed OS calls, not a live provider. |
| `u1-libraries-contract.c` | qWAVE/cabinet exports, nvapi/nvapi64 entry points and init/unload, Windows.Globalization factory and views, and x64 SAPI voice/token-category COM activation. |
| `u1-audio-session.c` | Audio session grouping, display name, icon, PID, QueryInterface, notification reference ownership, duplicate registration after a slot is freed, and cleanup at client destruction. |
| `u1-process-contract.c` | NtCreateUserProcess PS_CREATE_INFO initial/success states: InitFlags success-state handles, parameter and PEB fields, no-output path, invalid state rejection for x64 and WOW64 callers. |
| `u1-nls-contract.c` | Embedded activeCodePage UTF-8 manifest selects UTF-8 process code pages; CP_ACP/CP_THREAD_ACP accept table composition flags for pseudo code pages, while explicit CP_UTF8 retains strict flag and invalid-byte validation. |
| `u2-secur32-contract.c` | QueryContextAttributesExW/A exports and invalid-context status, SeciAllocateAndSetCallTarget/IPAddress/flags/free behavior, SAM-compatible and account-only name formats, and ERROR_NONE_MAPPED for unknown/directory formats. |
| `u2-display-shell-contract.c` | EnumDisplayMonitors/MonitorFromPoint through shcore GetDpiForMonitor effective/raw/angular and error statuses, GetScaleFactorForMonitor, shcore ordinal 190 SHWindowsPolicy, and stock icon resource locations from the imageres table. |
| `u2-setupapi-contract.c` | SetupDiGetClassImageList/GetClassImageIndex/DestroyClassImageList exports, empty-list initialization, null and short-buffer handling and retained SetupDiGetClassDescriptionA export. |
| `u2-windowscodecs-contract.c` | Built-in PNG decoder and encoder creation accepts a foreign vendor GUID after the U2 WIC vendor policy update. |
| `u3-sync-host.py` | Linux ASan/UBSan with production D3D recorders and mock Vulkan sinks. Checks output binding changes, clear counts and access masks, sparse timeline ordering, full wait arrays, rejected submissions, immediate descriptor pool ID reuse and physical device cache lifetime. Run separately with `python3 -I tests/compat/u3-sync-host.py OUTPUT_DIRECTORY`. No VM required. |
| `u3-d3d11-contract.c`, `u3-d3d12-contract.c`, `u3-vulkan-contract.c` | Guest pixel and buffer readback, rectangular clears, CBV subranges, typed descriptor creation, queue and fence behavior. Host-only checks do not substitute for VM execution. |
| `u4-kernel-vfs.c` | Embedded-NUL atom, working set and object type lengths, class 38 file ID layout, short-buffer retry, case and Unicode enumeration. |
| `u4-pipe-socket.c` | Named pipe quota, partial drain, FIFO writer wakeups, cancellation and peer close; loopback socket IOCTL sizes, invalid flags and exactly one overlapped DisconnectEx completion. |
| `u5-message-window.c` | Message-only vs. desktop searches and Z order, SetParent transitions and destruction during the synchronous hide callback. |
| `section-image-mapping.c` (U4) | Nonzero image offsets, out-of-range and misaligned views, one-page mapping and relocation using a table outside the view. |
| `designmode.c` | Both Windows.ApplicationModel.DesignMode statics are available from one factory; normal desktop execution is not design mode, writes only a WinRT Boolean, and cannot activate an instance. |
| `winrt-radio.c` | Exact Radio statics and parameterized IIDs, agile factory, completed enumeration and empty view/iterator behavior when no guest Radio backend exists. Unsupported selector, lookup and access requests fail without exposing hardware or granting access. |
| `exit-critical-section.c` | Builds a same-name fixture DLL beside the test EXE. Uncontended and recursive entry still work in process detach, but a contended entry finishes process termination without running the rest of the callback or changing the child exit code. A timeout only terminates the test's own child. |
| `ro-metadata.c` | Resolve the CLR's WinRT metadata API set and named WinTypes DLL, discover ancestor `.winmd` paths and child namespace hints, and parse or reject nested type names. Tests use empty file fixtures, not Microsoft binaries. |
| `registry-handles.c` | Zero/sign-extended predefined HKLM handles and rejection of invalid x64 upper bits; reads only the standard SOFTWARE key. |
| `shell32-exports.c` | Availability of unsuffixed, ANSI and Unicode ILCreateFromPath exports. |
| `shell-localized-name.c` | `SHGetLocalizedName` reads file and folder resource references from `desktop.ini`; absent or malformed metadata, invalid parameters and undersized output are rejected. The fixture lives beside the probe, not inside an installed application. |
| `window-style.c` | WS_VISIBLE style updates do not synthesize show/position/activation messages; nonclient redraw locks do not recursively activate windows; explicit ShowWindow retains its notifications. |
| `dpi-process-default.c` | Selecting the unset process DPI default does not synchronously reframe a hidden window owned by a non-pumping worker, change existing creation contexts/DPI, or synthesize refresh messages. New windows inherit the default, thread overrides and one-time selection remain effective. A 1.5-second worker watchdog bounds the old failure. |
| `setupapi-driver-ansi.c` | ANSI/Unicode driver enumeration and install-parameter exports resolve in both ABIs; invalid handles/list types/device elements are rejected, empty package lists report no records, failed calls leave output storage untouched. Mime has no installed driver-package records; no driver installation or encoding conversion success is simulated. |

`setupapi-create-device` verifies A/W exports and normal failure when new devnodes are unsupported, including empty device sets after the attempted calls, class/ABI/flags validation and untouched output. It does not install a driver or change any system configuration.

`dpi-process-default` exercises Mime's existing acceptance of an unset process default after a hidden HWND exists. Windows documents late process-default changes as unsupported; acceptance of that late call is not asserted as Windows conformance. Window contexts are captured at creation ([mixed-mode DPI](https://learn.microsoft.com/en-us/windows/win32/hidpi/high-dpi-improvements-for-desktop-applications)); an accepted default selection must not retroactively rewrite them or wait for their threads.

The RSA fixture directory is supplied at compile time by the runner, not hard-coded to a contributor's host. File tests use generated temporary names or directories and do not operate on application installs.

## Scope limits

These tests are an initial standalone suite, not a full Windows API conformance suite. Existing installer-specific MSI/MST, source-property, DuplicateFiles and original signed-binary regressions used external vendor schemas/files locally; those proprietary inputs are deliberately not included here. Such results do not substitute for independent upstream fixtures, native Windows interoperability, concurrency/failure-injection coverage, or complete application support.

The runtime tests use Mime's API headers/import libraries and encode Mime-side expectations. They have not been certified as portable native-Windows conformance tests. In particular, retention of shared pages after MEM_RESET is a paging-hint implementation, not a claim of actual memory reclamation.

Visual DWM/DXGI alpha regression: see [dwm-legacy-alpha.md](dwm-legacy-alpha.md).
Run it with host screenshot verification, separately from the console API runner.

`ums-discovery.c` is an x64-only test (compile with the same freestanding flags and kernel32 import library).
It checks that the UMS exports resolve through kernel32 to kernelbase, and that every operation returns
ERROR_NOT_SUPPORTED without creating an object or modifying output buffers. UMS execution is not implemented.
Microsoft documents the same unsupported-operation boundary on Windows 11:
https://learn.microsoft.com/en-us/windows/win32/procthread/user-mode-scheduling
The vendor ConCRT probe is kept with the round-18 evidence: it tests actual ordinary-thread task completion,
without changing the vendor runtime or disabling any protection. It is not part of the portable API test suite.
