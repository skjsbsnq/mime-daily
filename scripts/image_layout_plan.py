"""Plan ranges for a native Mime image; no PE rewriting or byte synthesis."""

import argparse
import json
from pathlib import Path
from kernel_pe import open_image


MAX_RVA = 0xFFFFFFFF
PAGE = 4096
MACHINES = {"x64", "arm64"}
ACCESS = {"R", "RX", "RW"}
DIRECTORIES = ("export", "import", "resource", "exception", "security", "basereloc", "debug",
               "architecture", "globalptr", "tls", "load_config", "bound_import", "iat",
               "delay_import", "com_descriptor")


def directory_name(value):
    if isinstance(value, str):
        name = value.casefold().removeprefix("image_directory_entry_").replace("-", "_")
        name = {"certificate": "security", "loadconfig": "load_config"}.get(name, name)
        value = DIRECTORIES.index(name) if name in DIRECTORIES else int(name, 16 if name.startswith("0x") else 10)
    if type(value) is not int or value not in range(len(DIRECTORIES)) or value == 4:
        raise ValueError(f"unsupported RVA directory: {value!r}")
    return DIRECTORIES[value]


def integer(value):
    if type(value) is not int or not 0 <= value <= MAX_RVA:
        raise ValueError(f"unexpected unsigned RVA/size: {value!r}")
    return value


def align_up(value, alignment):
    result = (value + alignment - 1) & -alignment
    return integer(result)


def make_layout(manifest):
    machine = manifest["machine"]
    alignment = integer(manifest["section_alignment"])
    header_size = integer(manifest["header_size"])
    if machine not in MACHINES:
        raise ValueError(f"unrecognized kernel image architecture: {machine}")
    if alignment < PAGE or alignment & (alignment - 1):
        raise ValueError("section alignment must be a power of two and at least a page")
    if header_size < 1:
        raise ValueError("headers must be present")

    sections = {}
    cursor = align_up(header_size, alignment)
    for row in manifest["sections"]:
        name = row["name"]
        permissions = row["permissions"]
        size = integer(row["virtual_size"])
        raw = integer(row["raw_size"])
        if name in sections or not name or len(name.encode("ascii")) > 8:
            raise ValueError(f"invalid or duplicate section name: {name!r}")
        if permissions not in ACCESS or not size:
            raise ValueError(f"{name}: invalid permissions or empty range")
        span = max(size, raw)
        fixed = row.get("fixed_rva")
        start = cursor if fixed is None else integer(fixed)
        if start < cursor or start % alignment:
            raise ValueError(f"{name}: out of order, overlapping, or unaligned start")
        cursor = align_up(start + span, alignment)
        sections[name] = {
            "name": name, "rva": start, "virtual_size": size,
            "raw_size": raw, "mapped_to_exclusive": cursor, "permissions": permissions,
        }

    if not sections:
        raise ValueError("at least one section is required")
    directories = {}
    for row in manifest["directories"]:
        name = directory_name(row["name"])
        section = sections[row["section"]]
        size = integer(row["size"])
        offset = integer(row["offset"])
        if name in directories or not size:
            raise ValueError(f"{name}: duplicate or empty directory")
        if offset + size > min(section["raw_size"], section["virtual_size"]):
            raise ValueError(f"{name}: directory escapes initialized section bytes")
        if row.get("require_permissions") not in {None, section["permissions"]}:
            raise ValueError(f"{name}: unexpected permissions for directory")
        directories[name] = {"rva": section["rva"] + offset, "size": size, "section": section["name"]}

    return {"machine": machine, "header_size": header_size, "size_of_image": cursor, "section_alignment": alignment,
            "sections": list(sections.values()), "directories": directories}


def verify_layout(plan, path):
    with open_image(path, plan["machine"]) as image:
        optional = image.OPTIONAL_HEADER
        if (optional.SectionAlignment != plan["section_alignment"] or optional.SizeOfImage != plan["size_of_image"]
                or optional.SizeOfHeaders != plan["header_size"] or len(image.sections) != len(plan["sections"])):
            raise ValueError("PE headers differ from the layout")
        extent = path.stat().st_size
        for actual, expected in zip(image.sections, plan["sections"]):
            permissions = "".join(name for name, bit in (("R", 0x40000000), ("W", 0x80000000), ("X", 0x20000000))
                                  if actual.Characteristics & bit)
            if (actual.Name.rstrip(b"\0").decode("ascii") != expected["name"]
                    or actual.VirtualAddress != expected["rva"] or actual.Misc_VirtualSize != expected["virtual_size"]
                    or actual.SizeOfRawData != expected["raw_size"] or permissions != expected["permissions"]
                    or actual.SizeOfRawData and (actual.PointerToRawData < optional.SizeOfHeaders
                                                 or actual.PointerToRawData + actual.SizeOfRawData > extent)):
                raise ValueError(f"{expected['name']}: final PE section differs from the layout")
        for name, expected in plan["directories"].items():
            index = DIRECTORIES.index(name)
            if index >= len(optional.DATA_DIRECTORY):
                raise ValueError(f"{name}: missing final PE directory")
            directory = optional.DATA_DIRECTORY[index]
            if (directory.VirtualAddress, directory.Size) != (expected["rva"], expected["size"]):
                raise ValueError(f"{name}: final PE directory differs from the layout")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("--verify-pe", type=Path, help="compare a linked kernel PE to the manifest")
    args = parser.parse_args()
    try:
        plan = make_layout(json.loads(args.manifest.read_text(encoding="utf-8")))
        if args.verify_pe:
            verify_layout(plan, args.verify_pe)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.exit(2, f"{exc}\n")
    print(json.dumps(plan, indent=2))


if __name__ == "__main__":
    main()
