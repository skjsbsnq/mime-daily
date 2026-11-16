# Missing intermediate discovery through AIA

`aia-chain.c` uses public certificates collected by a strictly verified TLS handshake with `rocket.snssdk.com` on 2026-11-15. There is no private key, account, device identifier, request query, token, or vendor modification in the fixture. The chain is leaf `*.snssdk.com` → RapidSSL TLS RSA CA G1 → DigiCert Global Root G2. The fixed verification time is 2026-11-15 UTC, within the fixture validity periods.

This is an explicitly network-enabled optional regression, not part of the default offline compatibility batch. It primes only the leaf's public `caIssuers` URL through the existing `cryptnet` API, which may issue a GET and retain the public issuer bytes in the existing URL cache. No application request is sent. Root trust is an **exclusive memory store**, not an added system/user ROOT entry.

Cases, in x64 and x86:

- AIA disabled and no intermediate in the supplied store: fail with a partial chain.
- Public issuer URL successfully primed, cache-only chain discovery: form the strict trusted three-element chain.
- AIA enabled: form the same trusted chain.
- Disabling AIA after priming still rejects the missing issuer.
- Modifying the leaf's signature does not become trusted through AIA.
- An empty exclusive-root store still rejects the resulting root.
- Engine-level AIA disable is respected.

`run-aia-chain.py --build <existing-mime-build> --mime <daily-mime> --output <new-empty-directory>` compiles and runs both architectures. It does not install, replace, start another build, stop the VM, reset a drive, alter ROOT/AuthRoot, or clear caches. The caller must confirm the executable is the one used by the current daily VM before running. An unreachable public issuer is an explicit fixture/priming failure, never a pass.

The previous builder failed both positive cases even after the independent retrieval API had successfully cached the issuer. The repaired builder succeeds while all negative cases remain rejected. This API result is not full application or account/network certification. Separate full-server-chain testing also verifies wrong-hostname rejection.
