#!/usr/bin/env python3
"""Build independent compatibility regressions; never restart a user's Mime VM."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
CASES = {
    "null-device": ["kernel32"],
    "memory-reset": ["kernel32"],
    "acl-paths": ["kernel32", "advapi32"],
    "rsa-decode": ["kernel32", "crypt32"],
    "copyfile-sharing": ["kernel32"],
    "registry-handles": ["kernel32", "advapi32"],
    "shell32-exports": ["kernel32"],
}


def command(args, **kwargs):
    print("+", subprocess.list2cmdline([str(arg) for arg in args]), flush=True)
    return subprocess.run([str(arg) for arg in args], check=True, **kwargs)


def assert_isolated_runtime(mime):
    if not mime.is_file():
        raise SystemExit("--mime must name an existing Mime executable")
    if not Path("/proc").is_dir():
        raise SystemExit("The automatic --run guard currently supports Linux only")
    for variable, default in [("XDG_DATA_HOME", Path.home() / ".local/share"),
                              ("XDG_STATE_HOME", Path.home() / ".local/state")]:
        value = os.environ.get(variable)
        if not value or Path(value).resolve() == default.resolve():
            raise SystemExit("Set an isolated " + variable + "; the daily environment is not allowed")
    p = subprocess.run(["pgrep", "-f", "^mime-vmm$"], capture_output=True, text=True)
    if p.returncode == 0:
        raise SystemExit("A Mime VM is already running. Refusing to switch, stop, or restart it.")
    if p.returncode != 1:
        raise SystemExit("Could not establish that no Mime VM is running")


def fixtures(output):
    directory = Path(tempfile.mkdtemp(prefix="rsa-fixtures-", dir=output))
    previous_mask = os.umask(0o077)
    try:
        (directory / "message.txt").write_bytes(b"Mime independent RSA compatibility regression\n")
        command(["openssl", "genrsa", "-traditional", "-out", directory / "private.pem", "2048"])
        command(["openssl", "rsa", "-in", directory / "private.pem", "-traditional", "-outform", "DER",
                 "-out", directory / "private.der"])
        command(["openssl", "rsa", "-in", directory / "private.pem", "-RSAPublicKey_out", "-outform", "DER",
                 "-out", directory / "public.der"])
        command(["openssl", "dgst", "-sha256", "-binary", "-out", directory / "hash.bin",
                 directory / "message.txt"])
        command(["openssl", "dgst", "-sha256", "-sign", directory / "private.pem", "-out",
                 directory / "expected.sig", directory / "message.txt"])
    finally:
        os.umask(previous_mask)
    return directory


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path, help="Existing Mime CMake build directory")
    parser.add_argument("--output", type=Path, help="Test output directory; defaults to BUILD/compat-tests")
    parser.add_argument("--run", action="store_true", help="Also run PE tests in an explicitly isolated environment")
    parser.add_argument("--mime", type=Path, help="Frozen Mime executable to use with --run")
    args = parser.parse_args()
    build = args.build.resolve()
    output = (args.output or build / "compat-tests").resolve()
    for executable in ("clang", "lld-link", "openssl"):
        if not shutil.which(executable):
            raise SystemExit("Required executable is unavailable: " + executable)
    if args.run:
        if not args.mime:
            parser.error("--run requires --mime")
        assert_isolated_runtime(args.mime.resolve())
    output.mkdir(parents=True, exist_ok=True)

    # This host-only test does not start Mime or read a C: drive.
    host = output / "cfb-write"
    command(["clang", "-std=c23", "-g", "-O1", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
             "-I", ROOT / "guest/lib/compound", HERE / "cfb-write.c",
             ROOT / "guest/lib/compound/compound.c", ROOT / "guest/lib/compound/write.c", "-o", host])
    with (output / "cfb-write.log").open("w") as log:
        command([host], stdout=log, stderr=subprocess.STDOUT)
    print((output / "cfb-write.log").read_text(), end="")
    material = fixtures(output)
    windows_directory = "Z:" + str(material).replace("/", "\\") + "\\"
    rsa_define = "-DMIME_RSA_FIXTURE_DIR=L" + json.dumps(windows_directory)

    binaries = []
    for arch, target in [("x64", "x86_64-pc-windows-msvc"), ("x86", "i686-pc-windows-msvc")]:
        library_directory = build / "lib" / arch
        for name, libraries in CASES.items():
            obj = output / (name + "-" + arch + ".obj")
            exe = output / (name + "-" + arch + ".exe")
            compile_args = ["clang", "--target=" + target, "-std=c23", "-ffreestanding",
                            "-fno-stack-protector", "-mno-stack-arg-probe", "-O1",
                            "-I", ROOT / "guest/include", "-I", ROOT / "guest/rtl"]
            if name == "rsa-decode":
                compile_args.append(rsa_define)
            command(compile_args + ["-c", HERE / (name + ".c"), "-o", obj])
            imports = [library_directory / (library + ".lib") for library in libraries]
            if not all(path.is_file() for path in imports):
                raise SystemExit("Build Mime first; expected import libraries are missing")
            command(["lld-link", "/entry:mainCRTStartup", "/subsystem:console", "/nodefaultlib",
                     "/out:" + str(exe), obj, *imports])
            binaries.append(exe)
    print("Host sanitizer regression passed; built %d PE regression programs." % len(binaries))
    if not args.run:
        print("PE programs were not executed. --run is opt-in and requires an isolated environment.")
        return
    # Check again after building so a user VM opened during compilation is not disturbed.
    assert_isolated_runtime(args.mime.resolve())
    for exe in binaries:
        log_path = exe.with_suffix(".log")
        with log_path.open("w") as log:
            command([args.mime.resolve(), "run", exe], stdout=log, stderr=subprocess.STDOUT, timeout=120)
        text = log_path.read_text(errors="replace")
        print(text, end="")
        if "FAIL" in text or "REGRESSION PASS" not in text:
            raise SystemExit("Regression did not report success: " + exe.name)
    print("All PE regressions passed. The test VM is left running; it was not stopped or restarted.")


if __name__ == "__main__":
    main()
