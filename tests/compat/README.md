# Independent compatibility regressions

These tests exercise the generic Windows API fixes without Autodesk binaries, product keys, proprietary MSI fixtures, account credentials, or third-party application patches.

## Build and run the host-only test

Build Mime first using the repository's normal instructions. The runner needs Python 3, Clang with C23 support, LLD, and OpenSSL.

```sh
python3 -I tests/compat/run.py --build build
```

This command:

1. Builds and runs the compound-file writer/reader regression under ASan and UBSan.
2. Generates an independent 2048-bit RSA test key and an OpenSSL reference signature under `build/compat-tests/`. The key material is disposable, owner-restricted test data; do not use it for any real identity or publish that directory.
3. Builds the API regressions for x64 and x86 using Mime's headers and generated import libraries.

It **does not start Mime or run the Windows programs** unless `--run` is explicitly supplied. All build products and generated key material stay outside the source tree when an out-of-tree build is used; the repository's default `/build/` directory is ignored.

## Optional isolated runtime tests

Mime has one VM per host user. Calling a different build or data environment can replace an existing machine. The runner therefore refuses runtime testing when any `mime-vmm` is already running, and never stops or restarts a VM itself.

Prepare an isolated, usable C: drive and freeze the intended `mime` build as an executable named `mime`. Set isolated `XDG_DATA_HOME` and `XDG_STATE_HOME`, and any GPU configuration required by your host. Then, while no user VM is running:

```sh
XDG_DATA_HOME=/absolute/path/to/test-data XDG_STATE_HOME=/absolute/path/to/test-state python3 -I tests/compat/run.py --build /absolute/path/to/build --run --mime /absolute/path/to/frozen/mime
```

The automatic runtime guard currently supports Linux. A test VM is left running after the suite; close it yourself only after checking that it has no user programs. Do not run the suite during an installation or while editing a document.

## Coverage

| Test | Coverage |
| --- | --- |
| `cfb-write.c` | Red-black-tree color/black-height/reachability for 1–256 directory entries; zero, small, mini-stream-boundary and large-stream contents round-tripped through the reader. |
| `null-device.c` | Real NUL handle state, EOF/discard, device type, async completion, duplication/closing, access rights, exact-list inheritance and rejected handles, waits, protected close, and handle counts. |
| `memory-reset.c` | Pagefile-backed shared views, retained coherence and protections, reset/discard/undo, range rejection, disk-backed mapping rejection, and private-memory control cases. |
| `acl-paths.c` | Inherited DACLs through backslash, forward-slash, relative, trailing-separator and extended DOS names; protected empty DACLs must remain denying. |
| `rsa-decode.c` | CryptDecodeObjectEx types 43/72, query/buffer/allocation modes, malformed/truncated DER rejection, BCrypt import, OpenSSL-signature equality and verification, tamper rejection, legacy type 19. |
| `copyfile-sharing.c` | Copying an open shared-writable source; exclusive-source and destination-sharing rejection; destination contents and unique temporary-file cleanup. |
| `registry-handles.c` | Zero/sign-extended predefined HKLM handles and rejection of invalid x64 upper bits; reads only the standard SOFTWARE key. |
| `shell32-exports.c` | Availability of unsuffixed, ANSI and Unicode ILCreateFromPath exports. |

The RSA fixture directory is supplied at compile time by the runner, not hard-coded to a contributor's host. File tests use generated temporary names or directories and do not operate on application installs.

## Scope limits

These tests are an initial standalone suite, not a full Windows API conformance suite. Existing installer-specific MSI/MST, source-property, DuplicateFiles and original signed-binary regressions used external vendor schemas/files locally; those proprietary inputs are deliberately not included here. Such results do not substitute for independent upstream fixtures, native Windows interoperability, concurrency/failure-injection coverage, or complete application support.

The runtime tests use Mime's API headers/import libraries and encode Mime-side expectations. They have not been certified as portable native-Windows conformance tests. In particular, retention of shared pages after MEM_RESET is a paging-hint implementation, not a claim of actual memory reclamation.
