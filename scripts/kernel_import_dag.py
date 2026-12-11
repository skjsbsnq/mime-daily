"""Build a dependency backlog from architecture-scoped driver evidence.

Each behavior's import_contracts records the driver_sha256, kernel_sha256,
table, canonical module!symbol (import), export_kind, signature, and loader
test evidence. A contract applies only to the pair of PEs it exercised.
"""

import argparse
from collections import defaultdict
from graphlib import CycleError, TopologicalSorter
import hashlib
import json
from pathlib import Path


from kernel_pe import open_image


KERNEL_NAMES = {"ntoskrnl.exe", "ntkrnlmp.exe", "ntkrnlpa.exe", "ntkrpamp.exe", "hal.dll"}


def canonical(module):
    name = module.casefold()
    return "ntoskrnl.exe" if name in KERNEL_NAMES else name


def image_exports(path, arch):
    entries = {}
    with open_image(path, arch, {0: "DIRECTORY_ENTRY_EXPORT"}) as image:
        if not hasattr(image, "DIRECTORY_ENTRY_EXPORT"):
            raise ValueError(f"{path}: kernel has no export directory")
        if image.get_warnings():
            raise ValueError(f"{path}: kernel PE has parse warnings: {image.get_warnings()}")
        for symbol in image.DIRECTORY_ENTRY_EXPORT.symbols:
            section = image.get_section_by_rva(symbol.address)
            if not symbol.address or section is None:
                continue
            value = {"ordinal": symbol.ordinal, "rva": symbol.address,
                     "kind": ("forwarder" if symbol.forwarder else
                              "code" if section.Characteristics & 0x20000000 else "data"),
                     "name": symbol.name.decode("ascii") if symbol.name else None,
                     "forwarder": symbol.forwarder.decode("ascii") if symbol.forwarder else None}
            entries[f"#{symbol.ordinal}"] = value
            if symbol.name:
                entries[symbol.name.decode("ascii")] = value
    return entries


def compare_exports(baseline, candidate):
    """RVAs may move. Preserve name and ordinal identity, export kind and aliases."""
    def aliases(exports):
        groups = defaultdict(set)
        for key, entry in exports.items():
            groups[entry["rva"]].add(key)
        return {key: groups[entry["rva"]] for key, entry in exports.items()}

    before_aliases, after_aliases = aliases(baseline), aliases(candidate)
    differences = []
    for symbol, before in sorted(baseline.items()):
        after = candidate.get(symbol)
        fields = [field for field in ("ordinal", "name", "kind", "forwarder")
                  if after and before[field] != after[field]]
        if after and before_aliases[symbol] != after_aliases[symbol] & baseline.keys():
            fields.append("aliases")
        if not after or fields:
            differences.append({"symbol": symbol, "before": before, "after": after, "changed": fields})
    return differences


def driver_imports(path, arch):
    imports = []
    with open_image(path, arch, {1: "DIRECTORY_ENTRY_IMPORT", 13: "DIRECTORY_ENTRY_DELAY_IMPORT"}) as image:
        for table, kind in (("DIRECTORY_ENTRY_IMPORT", "import"), ("DIRECTORY_ENTRY_DELAY_IMPORT", "delay")):
            for descriptor in getattr(image, table, []):
                for entry in descriptor.imports:
                    imports.append({"dll": descriptor.dll.decode("ascii"), "table": kind,
                                    "symbol": entry.name.decode("ascii") if entry.name else f"#{entry.ordinal}"})
        if image.get_warnings():
            raise ValueError(f"{path}: driver PE has parse warnings: {image.get_warnings()}")
    return {"name": path.name, "arch": arch, "evidence": hashlib.sha256(path.read_bytes()).hexdigest(),
            "imports": imports}


STATES = {"baseline", "equivalent", "partial", "missing", "blocked"}


def export_inventory(path):
    """Read DEF declarations or a one-name-per-line inventory without editing it."""
    lines = path.read_text(encoding="utf-8-sig").splitlines()
    is_def = any(line.split(";", 1)[0].strip().upper() == "EXPORTS" for line in lines)
    declarations = set()
    lookup = set()
    inside = not is_def
    for raw in lines:
        line = raw.split(";", 1)[0].strip()
        if line.upper() == "EXPORTS":
            inside = True
            continue
        if not inside or not line:
            continue

        words = line.replace("=", " = ").split()
        name = words[0]
        if name in declarations:
            raise ValueError(f"{path}: duplicate declaration for {name}")
        declarations.add(name)

        # A NONAME DEF entry still has an internal symbol, but IAT lookups use its ordinal.
        option_start = 3 if len(words) > 2 and words[1] == "=" else 1
        options = {option.upper() for option in words[option_start:]}
        if "NONAME" not in options:
            lookup.add(name)
        for option in options:
            if option.startswith("@") and option[1:].isdigit():
                ordinal = f"#{int(option[1:])}"
                if ordinal in lookup:
                    raise ValueError(f"{path}: duplicate explicit ordinal {ordinal}")
                lookup.add(ordinal)
    return declarations, lookup


def build_backlog(local, upstream, manifest, arch, final_exports, kernel_sha256=None):
    local_names, local_lookup = local
    upstream_names, upstream_lookup = upstream
    local_only = local_names - upstream_names
    upstream_only = upstream_names - local_names
    rows = manifest["behaviors"]
    behaviors = {}
    owners = {}
    for row in rows:
        if arch not in row["architectures"]:
            continue
        identifier = row["id"]
        if identifier in behaviors or row["state"] not in STATES:
            raise ValueError(f"duplicate behavior or unsupported state: {identifier}")
        if row["state"] in {"baseline", "equivalent"} and not row.get("contract_evidence"):
            raise ValueError(f"{identifier}: current evidence required")
        behaviors[identifier] = row
        for entry in row["imports"]:
            token = entry.casefold().partition("!")[0]
            export = entry.partition("!")[2]
            if not token or not export:
                raise ValueError(f"{identifier}: use module!symbol for {entry}")
            key = (canonical(token), export)
            if key in owners:
                raise ValueError(f"ambiguous import owner: {entry}")
            owners[key] = identifier

    incoming = {}
    for identifier, row in behaviors.items():
        need = set(row["requires"])
        unknown = need - behaviors.keys()
        if unknown:
            raise ValueError(f"{identifier}: unresolved dependency {sorted(unknown)}")
        incoming[identifier] = sorted(need)
    try:
        order = list(TopologicalSorter(incoming).static_order())
    except CycleError as exc:
        raise ValueError(f"dependency cycle: {exc.args[1]}") from exc

    driver_evidence = defaultdict(list)
    unmapped = []
    visited = set()

    def include(identifier):
        pending = [identifier]
        while pending:
            predecessor = pending.pop()
            if predecessor in visited:
                continue
            visited.add(predecessor)
            pending.extend(incoming[predecessor])

    for driver in manifest["drivers"]:
        if driver["arch"] != arch:
            continue
        for imported in driver["imports"]:
            module, name = canonical(imported["dll"]), imported["symbol"]
            row = {"driver": driver["name"], "evidence": driver["evidence"],
                   "dll": imported["dll"], "canonical_dll": module, "table": imported.get("table"), "symbol": name, "failure": imported.get("failure")}
            if module == "ntoskrnl.exe":
                row["final_export"] = final_exports.get(name)
                row["local_import_in_inventory"] = name in local_lookup
                row["upstream_import_in_inventory"] = name in upstream_lookup
            identifier = owners.get((module, name))
            if identifier is None:
                unmapped.append(row)
            else:
                driver_evidence[identifier].append(row)
                include(identifier)
    mapped_nt_names = {name for module, name in owners if module == "ntoskrnl.exe"}
    backlog = []
    readiness = {}
    for identifier in order:
        row = behaviors[identifier]
        ready = row["state"] in {"equivalent", "baseline"}
        blocked_by = sorted(dep for dep in incoming[identifier] if not readiness[dep])
        missing = []
        for entry in row["imports"]:
            dll, symbol = entry.split("!", 1)
            export = final_exports.get(symbol) if canonical(dll) == "ntoskrnl.exe" else None
            if not export or export["forwarder"]:
                missing.append(entry)
        unverified = []
        for imported in driver_evidence[identifier]:
            name = imported["symbol"]
            module = imported["canonical_dll"]
            export = imported.get("final_export")
            # Evidence must identify the importing binary, import kind,
            # export kind and ABI exercised through the loader.
            driver_hash = imported["evidence"]
            verified = kernel_sha256 and export and len(driver_hash) == 64 and all(
                char in "0123456789abcdef" for char in driver_hash
            ) and any(
                item["driver_sha256"] == driver_hash and item["kernel_sha256"] == kernel_sha256
                and item["table"] == imported["table"] and item["import"] == f"{module}!{name}"
                and item["export_kind"] == export["kind"] and item.get("signature") and item.get("evidence")
                for item in row.get("import_contracts", [])
            )
            if imported["table"] != "import" or not verified or imported["failure"]:
                unverified.append(imported)
        # Without an observed consumer, a declaration and its final export
        # do not demonstrate a contract for the imports assigned to it.
        observed = {(item["canonical_dll"], item["symbol"]) for item in driver_evidence[identifier]}
        unobserved = [entry for entry in row["imports"]
                      if (canonical(entry.split("!", 1)[0]), entry.split("!", 1)[1]) not in observed]
        readiness[identifier] = ready and not blocked_by and not missing and not unverified and not unobserved
        if identifier in visited:
            backlog.append({**row, "direct_evidence": driver_evidence[identifier],
                            "ready_with_dependencies": readiness[identifier],
                            "unverified_exports": missing, "unverified_imports": unverified,
                            "unobserved_exports": unobserved, "blocked_by": blocked_by})
    return {
        "architecture": arch,
        "counts": {"local": len(local_names), "upstream": len(upstream_names),
                   "local_only": len(local_only), "upstream_only": len(upstream_only)},
        "local_declarations_to_preserve": sorted(local_names),
        "local_lookup_entries_to_preserve": sorted(local_lookup),
        "unmapped_upstream_names": sorted(upstream_only - mapped_nt_names),
        "unmapped_driver_imports": unmapped,
        "observed_import_dependency_order": backlog,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=["x64", "arm64", "x86"], required=True)
    parser.add_argument("--local", type=Path, required=True)
    parser.add_argument("--upstream", type=Path, required=True)
    parser.add_argument("--evidence", type=Path, required=True)
    parser.add_argument("--image", type=Path, help="final local ntoskrnl PE used for readiness")
    parser.add_argument("--baseline-image", type=Path, help="final baseline ntoskrnl PE for export comparison")
    parser.add_argument("--driver", type=Path, action="append", default=[], help="inspect regular and delay imports")
    args = parser.parse_args()
    try:
        evidence = json.loads(args.evidence.read_text(encoding="utf-8"))
        evidence["drivers"].extend(driver_imports(path, args.arch) for path in args.driver)
        exports = image_exports(args.image, args.arch) if args.image else {}
        final_hash = hashlib.sha256(args.image.read_bytes()).hexdigest() if args.image else None
        result = build_backlog(export_inventory(args.local), export_inventory(args.upstream), evidence, args.arch,
                               exports, final_hash)
        result["final_image_sha256"] = final_hash
        if args.baseline_image and not args.image:
            raise ValueError("--baseline-image requires a final candidate --image")
        if args.baseline_image:
            baseline = image_exports(args.baseline_image, args.arch)
            differences = compare_exports(baseline, exports)
            result["baseline_image_sha256"] = hashlib.sha256(args.baseline_image.read_bytes()).hexdigest()
            result["export_compatibility"] = {"compatible": not differences, "differences": differences}
        else:
            result["export_compatibility"] = None
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.exit(2, f"{exc}\n")
    print(json.dumps(result, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
