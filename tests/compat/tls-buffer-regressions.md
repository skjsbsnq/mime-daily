# TLS post-handshake and Vulkan buffer-dispatch regressions

These cover compatibility defects observed with Qt 6.2.2 and simultaneous Nvidia/RADV connections. They do not disable certificate checks, vendor guards, or Vulkan memory rules.

## TLS state transition (host ASan/UBSan)

Run `python3 -I tests/compat/run-tls-post-handshake.py --output /absolute/new/output`.

The runner extracts the actual `TlsPostHandshake` function from `guest/secur32/tls.c` and compiles it with a minimal TLS-state structure and stubbed output helpers. It verifies that empty/short SSPI resume calls retain `PendingSkip`, exact/surplus input consumes it once, and key-update/shutdown output is still emitted without prematurely forgetting the record. This is a state-machine unit test, not cryptographic or full SSPI ABI certification. Actual Qt handshake/record consumption must also be checked in the app. The old implementation fails at the empty-input retention assertion.

## Vulkan dispatch (host ASan/UBSan)

Compile `tests/compat/vulkan-buffer-dispatch.c` with C23, pthreads, ASan/UBSan and `-I third_party/khronos`.

It exercises the production `host/vulkan/import-buffer.h` with distinct fake ICD callbacks: registering B must not change A's driver; explicit external-memory chains remain intact; forgetting A must leave B alive; reused device keys register correctly; unknown devices are rejected without changing output. It does not prove a hardware driver is correct. The former process-global function pointer fails when A creates a buffer after B registers.

## Real GPU connections (x64 PE)

Compile `vulkan-multiadapter.c` as a console PE with the Mime headers and Khronos headers; link `kernel32.lib` and `vulkan-1.lib`. In one existing VM, launch two copies concurrently with arguments `0` and `1`. Both copies create their own device on a different physical adapter, synchronize using two test-only named events, and each create/query/destroy 64 buffers. Both must print `VULKAN MULTIADAPTER REGRESSION PASS`. A missing second GPU is not a PASS.

Mime currently keeps one host logical device per connection, so the two-adapter test uses two processes/connections rather than trying to create two logical devices in one connection. It does not recreate the user's C: drive, change ICD preferences, allocate external user files, or certify all rendering/resize/minimize behavior.
