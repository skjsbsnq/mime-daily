#!/usr/bin/env python3
"""Check the B9 baseline contracts without starting a VM or using external tools.

The default invocation accepts the pre-W01 cfgmgr32 linkage state as a
pending item.  Use --strict-linkage after W01 is applied to make that item a
hard gate.  --inject-failure changes only in-memory check inputs and is useful
for exercising the negative path of the harness itself.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path


EXPECTED_MANIFEST_PATHS = [
    "System32/advapi32.dll",
    "System32/bcrypt.dll",
    "System32/bcryptprimitives.dll",
    "System32/combase.dll",
    "System32/crypt32.dll",
    "System32/dbghelp.dll",
    "System32/gdi32.dll",
    "System32/kernel32.dll",
    "System32/msvcrt.dll",
    "System32/ntdll.dll",
    "System32/ole32.dll",
    "System32/oleaut32.dll",
    "System32/profapi.dll",
    "System32/setupapi.dll",
    "System32/shell32.dll",
    "System32/shlwapi.dll",
    "System32/ucrtbase.dll",
    "System32/user32.dll",
    "System32/win32u.dll",
    "System32/wininet.dll",
    "System32/wow64.dll",
    "System32/ws2_32.dll",
    "SysWOW64/bcrypt.dll",
    "SysWOW64/gdi32.dll",
    "SysWOW64/kernel32.dll",
    "SysWOW64/msvcrt.dll",
    "SysWOW64/ntdll.dll",
    "SysWOW64/oleaut32.dll",
    "SysWOW64/ucrtbase.dll",
    "SysWOW64/user32.dll",
    "SysWOW64/win32u.dll",
]

EXPECTED_ICU_EXPORTS = [
    "ubrk_close",
    "ubrk_first",
    "ubrk_getRuleStatus",
    "ubrk_next",
    "ubrk_open",
    "ubrk_setUText",
    "utext_close",
    "utext_openUTF8",
]

CHECK_NAMES = (
    "manifest",
    "paths",
    "flush",
    "vulkan",
    "linkage",
    "icu",
    "acl",
)


class Result:
    def __init__(self, name: str, status: str, detail: str):
        self.name = name
        self.status = status
        self.detail = detail


def text(root: Path, relative: str) -> str:
    return (root / relative).read_text(encoding="utf-8")


def injected(name: str, failures: set[str]) -> bool:
    return name in failures or "all" in failures


def check_manifest(root: Path, failures: set[str]) -> Result:
    name = "manifest"
    if injected(name, failures):
        return Result(name, "FAIL", "failure injected")
    path = root / "data/genuine-x64.manifest"
    try:
        raw = path.read_text(encoding="utf-8")
    except OSError as error:
        return Result(name, "FAIL", f"cannot read {path}: {error}")
    lines = [line.rstrip("\r\n") for line in raw.splitlines() if line.strip()]
    if len(lines) != 32:
        return Result(name, "FAIL", f"expected 32 non-empty lines, found {len(lines)}")
    if lines[0] != "# build 26300.9457":
        return Result(name, "FAIL", f"unexpected build marker {lines[0]!r}")
    entries = lines[1:]
    paths = []
    for line_number, line in enumerate(entries, 2):
        fields = line.split("\t")
        if len(fields) != 4:
            return Result(name, "FAIL", f"line {line_number} does not have four tab-separated fields")
        entry_path, digest, image_base, image_size = fields
        if not re.fullmatch(r"(?:System32|SysWOW64)/[^/]+\.dll", entry_path):
            return Result(name, "FAIL", f"line {line_number} has invalid path {entry_path!r}")
        if not re.fullmatch(r"[0-9a-f]{64}", digest):
            return Result(name, "FAIL", f"line {line_number} has an invalid SHA-256 field")
        if not re.fullmatch(r"[0-9A-F]+", image_base) or not re.fullmatch(r"[0-9]+", image_size):
            return Result(name, "FAIL", f"line {line_number} has invalid image metadata")
        paths.append(entry_path)
    if paths != EXPECTED_MANIFEST_PATHS:
        return Result(name, "FAIL", "DLL path/order baseline differs from the 31-entry contract")
    return Result(name, "PASS", "32 non-empty lines, build marker, 31 ordered DLL entries")


def check_paths(root: Path, failures: set[str]) -> Result:
    name = "paths"
    if injected(name, failures):
        return Result(name, "FAIL", "failure injected")
    try:
        fs = text(root, "host/vmm/fs.c")
        paths = text(root, "host/paths.c")
        boot = text(root, "guest/ntos/cm/boot.c")
    except OSError as error:
        return Result(name, "FAIL", f"cannot read path policy source: {error}")
    forbidden_fs = ("XDG_", 'getenv("HOME")', "USERPROFILE", "HOMEDRIVE", "HOMEPATH")
    present = [marker for marker in forbidden_fs if marker in fs]
    if present:
        return Result(name, "FAIL", f"host/vmm/fs.c contains profile/home mapping markers {present}")
    required_paths = (
        'snprintf(paths->drive_c, sizeof(paths->drive_c), "%s/drive_c", paths->data);',
        "const char *rest = relative_to_root(host, paths->drive_c);",
        "drive = 'Z';",
        "mime_paths_drive_root(paths, guest[0], root, sizeof(root))",
    )
    missing = [marker for marker in required_paths if marker not in paths]
    if missing:
        return Result(name, "FAIL", f"host path setup is missing {missing[0]!r}")
    required_profile = (
        '_snwprintf(text, RTL_NUMBER_OF(text) - 1, L"C:\\\\Users\\\\%ls", user);',
        'set_sz(path, L"USERPROFILE", REG_SZ, text);',
        'set_sz(path, L"HOMEDRIVE", REG_SZ, L"C:");',
        'set_sz(path, L"HOMEPATH", REG_SZ, text + 2);',
    )
    missing = [marker for marker in required_profile if marker not in boot]
    if missing:
        return Result(name, "FAIL", f"Windows profile setup is missing {missing[0]!r}")
    return Result(name, "PASS", "C: profile markers remain in guest boot setup, host paths fall back to Z:")


def check_flush(root: Path, failures: set[str]) -> Result:
    name = "flush"
    if injected(name, failures):
        return Result(name, "FAIL", "failure injected")
    try:
        source = text(root, "host/vmm/fs.c")
    except OSError as error:
        return Result(name, "FAIL", f"cannot read host/vmm/fs.c: {error}")
    required = (
        "static uint64_t flush_fd(int fd)",
        "result = fsync(fd);",
        "} while (result != 0 && errno == EINTR);",
        "case MIME_HC_FS_FLUSH:",
        "int fd = dup(fh->fd);",
        "status = flush_fd(fd);",
        "close(fd);",
        "return result == 0 ? MIME_HC_STATUS_OK : errno_status(errno);",
    )
    missing = [marker for marker in required if marker not in source]
    if missing:
        return Result(name, "FAIL", f"flush durability marker missing {missing[0]!r}")
    return Result(name, "PASS", "MIME_HC_FS_FLUSH duplicates the descriptor and retries fsync on EINTR")


def check_vulkan(root: Path, failures: set[str]) -> Result:
    name = "vulkan"
    if injected(name, failures):
        return Result(name, "FAIL", "failure injected")
    files = {
        "header": "guest/vulkan-1/mvk_guest.h",
        "implementation": "guest/vulkan-1/main.c",
        "host fixture": "tests/compat/u3-vulkan-1-sync-host.c",
    }
    sources = {}
    try:
        sources = {label: text(root, relative) for label, relative in files.items()}
    except OSError as error:
        return Result(name, "FAIL", f"cannot read Vulkan contract source: {error}")
    signatures = {}
    for label, source in sources.items():
        match = re.search(r"(?m)^\s*(BOOL|void)\s+mvk_call_end\s*\(\s*MvkEncoder\s*\*e\s*\)", source)
        if not match:
            return Result(name, "FAIL", f"{label} has no mvk_call_end declaration/definition")
        signatures[label] = match.group(1)
    if any(signature != "BOOL" for signature in signatures.values()):
        return Result(name, "FAIL", "mvk_call_end return types are " + ", ".join(f"{k}={v}" for k, v in signatures.items()))
    if "return FALSE;" not in sources["implementation"] or "return TRUE;" not in sources["implementation"]:
        return Result(name, "FAIL", "BOOL implementation lacks explicit success/failure returns")
    return Result(name, "PASS", "header, implementation, and U3 host fixture use BOOL")


def check_linkage(root: Path, failures: set[str], strict: bool) -> Result:
    name = "linkage"
    if injected(name, failures):
        return Result(name, "FAIL", "failure injected")
    private_relative = "guest/cfgmgr32/cfgmgr32_private.h"
    extra_relative = "guest/cfgmgr32/extra.c"
    try:
        private = text(root, private_relative)
        extra = text(root, extra_relative)
    except OSError as error:
        return Result(name, "FAIL", f"cannot read cfgmgr32 linkage source: {error}")
    names = ("format_guid", "from_registry", "interface_path")
    missing_header = [item for item in names if not re.search(rf"(?m)^\s*(?:BOOL|CONFIGRET|void)\s+{item}\s*\(", private)]
    if missing_header:
        return Result(name, "FAIL", f"private header lacks declaration for {missing_header[0]}")
    static_definitions = []
    for item in names:
        definition = re.search(rf"(?m)^\s*(static\s+)?(?:BOOL|CONFIGRET|void)\s+{item}\s*\(", extra)
        if not definition:
            return Result(name, "FAIL", f"extra.c lacks definition for {item}")
        if definition.group(1):
            static_definitions.append(item)
    if static_definitions:
        detail = "pre-W01 pending: static definitions remain for " + ", ".join(static_definitions)
        return Result(name, "FAIL" if strict else "PENDING", detail)
    return Result(name, "PASS", "three private-header helpers have external definitions")


def check_icu(root: Path, failures: set[str]) -> Result:
    name = "icu"
    if injected(name, failures):
        return Result(name, "FAIL", "failure injected")
    try:
        source = text(root, "guest/icu/icu.def")
    except OSError as error:
        return Result(name, "FAIL", f"cannot read guest/icu/icu.def: {error}")
    lines = [line.strip() for line in source.splitlines() if line.strip() and not line.lstrip().startswith(";")]
    if lines[:2] != ["LIBRARY icu.dll", "EXPORTS"]:
        return Result(name, "FAIL", "icu.def header is not the expected LIBRARY/EXPORTS pair")
    exports = lines[2:]
    if exports != EXPECTED_ICU_EXPORTS:
        return Result(name, "FAIL", f"expected 8 ICU exports in baseline order, found {len(exports)}")
    return Result(name, "PASS", "icu.def contains the eight baseline exports")


def check_acl(root: Path, failures: set[str]) -> Result:
    name = "acl"
    if injected(name, failures):
        return Result(name, "FAIL", "failure injected")
    try:
        source = text(root, "guest/rtl/secobj.c")
    except OSError as error:
        return Result(name, "FAIL", f"cannot read guest/rtl/secobj.c: {error}")
    required = (
        "protected list keeps its inherited aces too",
        "keep_aces(&aces, creator_acl, in->auto_inherit && !protect",
        "if (NT_SUCCESS(status) && !protect && parent_acl && (in->auto_inherit || !explicit_present))",
        "scratch.data[1] |= INHERITED_ACE;",
        "out->data[out->length - size + 1] |= INHERITED_ACE;",
    )
    missing = [marker for marker in required if marker not in source]
    if missing:
        return Result(name, "FAIL", f"inherited-ACE preservation marker missing {missing[0]!r}")
    return Result(name, "PASS", "auto-inherit and protected-list paths preserve inherited ACEs")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", nargs="?", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--strict-linkage", action="store_true", help="fail when W01 external linkage is not present")
    parser.add_argument("--inject-failure", choices=(*CHECK_NAMES, "all"), help="tamper with one check in memory")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    failures = {args.inject_failure} if args.inject_failure else set()

    results = [
        check_manifest(root, failures),
        check_paths(root, failures),
        check_flush(root, failures),
        check_vulkan(root, failures),
        check_linkage(root, failures, args.strict_linkage),
        check_icu(root, failures),
        check_acl(root, failures),
    ]
    for result in results:
        print(f"{result.status:7} {result.name}: {result.detail}")
    failed = [result for result in results if result.status == "FAIL"]
    pending = [result for result in results if result.status == "PENDING"]
    summary = f"{len(results) - len(failed) - len(pending)} passed, {len(pending)} pending, {len(failed)} failed"
    print(f"b9-baseline-contract-host: {summary}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
