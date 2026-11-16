#!/usr/bin/env python3
"""Build independent x64/x86 folder-selection PEs. NEVER invokes Mime or a guest."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
TARGETS = {"x64": ("x86_64-pc-windows-msvc", 0x8664), "x86": ("i686-pc-windows-msvc", 0x14C)}
LIBRARIES = ("kernel32", "user32", "ole32", "shell32")


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def command(args):
    args = [str(arg) for arg in args]
    print("+", subprocess.list2cmdline(args), flush=True)
    subprocess.run(args, check=True, timeout=120)
    return args


def pe_machine(path):
    with path.open("rb") as stream:
        if stream.read(2) != b"MZ":
            raise SystemExit("Not a PE: " + str(path))
        stream.seek(0x3C)
        offset = struct.unpack("<I", stream.read(4))[0]
        stream.seek(offset)
        if stream.read(4) != b"PE\0\0":
            raise SystemExit("Invalid PE signature: " + str(path))
        return struct.unpack("<H", stream.read(2))[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path, help="Existing Mime CMake build directory (imports only)")
    parser.add_argument("--output", type=Path, help="Defaults to BUILD/folder-selection-tests")
    parser.add_argument("--arch", choices=["both", *TARGETS], default="both")
    args = parser.parse_args()
    build = args.build.resolve()
    output = (args.output or build / "folder-selection-tests").resolve()
    cache = build / "CMakeCache.txt"
    prefix = "CMAKE_HOME_DIRECTORY:INTERNAL="
    origins = [line[len(prefix):] for line in cache.read_text().splitlines() if line.startswith(prefix)]
    if len(origins) != 1 or Path(origins[0]).resolve() != ROOT:
        parser.error("CMake source must be this cumulative working tree, not another checkout")
    for executable in ("clang", "lld-link"):
        if not shutil.which(executable):
            parser.error("Required executable unavailable: " + executable)
    if output == ROOT or ROOT in output.parents:
        parser.error("Keep generated artifacts outside the source tree")
    output.mkdir(parents=True, exist_ok=True)
    source = HERE / "folder-selection.c"
    manifest = {"source": str(source), "source_sha256": sha256(source), "build": str(build),
                "runtime_executed": False, "cases_per_arch": 12, "binaries": []}
    for arch, (target, machine) in TARGETS.items():
        if args.arch not in ("both", arch):
            continue
        imports = [build / "lib" / arch / (name + ".lib") for name in LIBRARIES]
        for path in imports:
            if not path.is_file():
                parser.error("Missing existing import library: " + str(path))
        obj = output / ("folder-selection-" + arch + ".obj")
        exe = obj.with_suffix(".exe")
        commands = [command([
            "clang", "--target=" + target, "-std=c23", "-ffreestanding", "-fno-stack-protector",
            "-mno-stack-arg-probe", "-O1", "-Wall", "-Wextra", "-Werror",
            "-I", ROOT / "guest/include", "-I", ROOT / "guest/rtl", "-c", source, "-o", obj,
        ])]
        commands.append(command(["lld-link", "/entry:mainCRTStartup", "/subsystem:console", "/nodefaultlib",
                                 "/out:" + str(exe), obj, *imports]))
        if pe_machine(exe) != machine:
            raise SystemExit("Wrong PE architecture: " + str(exe))
        manifest["binaries"].append({"arch": arch, "path": str(exe), "sha256": sha256(exe),
                                     "pe_machine": hex(machine), "commands": commands})
    (output / "folder-selection-build.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print("Built %d PE(s), 12 result-path cases per PE. NOT EXECUTED." % len(manifest["binaries"]))
    print("Build-only by design: no --run/--mime, VM starts/stops, settings, or drive changes.")


if __name__ == "__main__":
    main()
