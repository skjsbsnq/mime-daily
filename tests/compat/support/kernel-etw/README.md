# Kernel ETW fixture

`build.sh <candidate-build> <output> [x64|arm64]` links a native test driver and
native and x86 clients against the candidate import libraries.

The clients expect `MimeKernelEtwContract.sys` in the guest drivers directory.
Use a fixture driver permitted by the guest's existing code-integrity policy.
The main test needs an account authorized to control traces and load the driver.
It creates and removes a demand-start service and a temporary ETL file. Run the
client with `deny` under an unprivileged account to test channel creation denial
without a driver. Exit code zero means all assertions for that invocation passed.

The main test covers enable before registration, capture and disable callbacks,
self-unregistration, stale handles, per-session event filters, payload bounds,
owner checks, and mixed user/kernel delivery through realtime and ETL readers.
