#!/usr/bin/env python3
"""Build and run the B2 host-side unit tests without starting a VM."""
from pathlib import Path
import subprocess
import sys

here = Path(__file__).resolve().parent
root = here.parents[1]
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)

base = ["-std=gnu23", "-g", "-O1", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
        "-fno-omit-frame-pointer", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
        "-I", str(root / "include"), "-I", str(root / "host"),
        "-I", str(root / "host/vmm"), "-I", str(root / "guest/include")]

for name in ("b2-paths-host", "b2-pci-host", "b2-linux-pci-host", "b2-pnp-property-host"):
    exe = out / name
    flags = base + (["-fshort-wchar"] if name == "b2-pnp-property-host" else [])
    subprocess.run(["clang", *flags, str(here / (name + ".c")), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=30)
print("b2-host: PASS")
