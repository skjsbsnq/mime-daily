#!/usr/bin/env python3
"""Join opt-in Mime D3D11 Present records from one VM log. No cross-clock subtraction."""
import argparse
import json
import re
from collections import Counter, defaultdict
from pathlib import Path

STAGES = ("context_lock", "prelude", "slot_wait", "guest_acquire", "record", "guest_submit",
          "guest_queue_lock", "wire_present", "latency_wait", "finish")
GUEST_FIELDS = set("call at total mask object hz interval flags result latency serial slot_target latency_target ticks0 ticks5".split())
HOST_COMMON = "chain index at_ns total_ns"
HOST_FIELDS = {
    "acquire": set((HOST_COMMON + " queued_ns queue_lock_ns submit_ns result").split()),
    "job": set((HOST_COMMON + " age_ns depth async").split()),
    "native": set((HOST_COMMON + " requested actual acquires submits presents acquire_result present_result").split()),
    "native_stages": set("fence_ns acquire_ns record_ns queue_lock_ns submit_ns swapchain_lock_ns present_ns".split()),
}
LOG = re.compile(r"\b(dx11-(?:guest|host)(?:-summary)?) (.*)")


def collect(lines):
    guest, host = defaultdict(dict), defaultdict(dict)
    summaries, bad = [], set()
    malformed = 0
    for line in lines:
        match = LOG.search(line)
        if not match:
            continue
        kind, fields = match.groups()
        try:
            pairs = [entry.split("=", 1) for entry in fields.split()]
            row = dict(pairs)
            if len(row) != len(pairs):
                raise ValueError("duplicate field")
            if kind.endswith("-summary"):
                if row.get("v") != "1":
                    raise ValueError("unsupported summary version")
                summaries.append(dict(source=kind, **row))
                continue
            key = int(row.pop("key"), 16)
            if not 0 < key < 2**64:
                raise ValueError("invalid key")
            if kind == "dx11-guest":
                if not row or row.keys() & guest[key].keys():
                    bad.add(key)
                guest[key].update(row)
            else:
                span = row.pop("span")
                if span in host[key]:
                    bad.add(key)
                host[key][span] = row
        except (KeyError, ValueError):
            malformed += 1
    return guest, host, summaries, bad, malformed


def guest_row(row):
    if row.keys() != GUEST_FIELDS:
        raise ValueError("incomplete guest record")
    ticks = [int(t, 16) for field in ("ticks0", "ticks5") for t in row[field].split(",")]
    hz, total, mask = int(row["hz"]), int(row["total"]), int(row["mask"], 16)
    if (hz <= 0 or len(ticks) != len(STAGES) or sum(ticks) != total or
            not 0 < mask < (1 << len(STAGES)) or not mask & 1 or
            any(t < 0 or (t and not (mask >> i & 1)) for i, t in enumerate(ticks))):
        raise ValueError("invalid guest stage totals")
    return {
        "object": row["object"], "call": int(row["call"]), "qpc_at": int(row["at"]), "qpc_hz": hz,
        "interval": int(row["interval"]), "flags": int(row["flags"], 16), "result": int(row["result"], 16),
        "max_latency": int(row["latency"]), "serial": int(row["serial"]), "slot_target": int(row["slot_target"]),
        "latency_target": int(row["latency_target"]),
        "total_ns": (total * 10**9 + hz // 2) // hz,
        "stages_ns": {name: (t * 10**9 + hz // 2) // hz if mask >> i & 1 else None
                      for i, (name, t) in enumerate(zip(STAGES, ticks))},
    }


HOST_QUEUE_FIELDS = {
    "acquire": {"queue", "mutex", "queue_lock_at_ns"},
    "native": {"queue", "mutex"},
    "native_stages": {"submit_at_ns", "present_at_ns"},
}


def host_rows(spans):
    records = {}
    for name, row in spans.items():
        if name not in HOST_FIELDS:
            raise ValueError("unknown host span")
        required = HOST_FIELDS[name] | {"conn"}
        with_queue = required | HOST_QUEUE_FIELDS.get(name, set())
        allowed = (required, with_queue, with_queue | {"early"}) if name == "acquire" else (required, with_queue)
        if row.keys() not in allowed:
            raise ValueError("incomplete host record")
        records[name] = {k: int(v) for k, v in row.items()}
        if any(v < 0 for k, v in records[name].items() if not k.endswith("result")):
            raise ValueError("negative host value")
    location = {(r["conn"], r["chain"], r["index"]) for r in records.values() if "chain" in r}
    if len(location) > 1 or len({r["conn"] for r in records.values()}) > 1:
        raise ValueError("conflicting host locations for one key")
    if "native" in records and "native_stages" in records:
        native, stages = records["native"], records["native_stages"]
        if sum(stages[k] for k in HOST_FIELDS["native_stages"]) > native["total_ns"]:
            raise ValueError("native stage sum exceeds total")
        for stage in ("submit", "present"):
            at = stages.get(f"{stage}_at_ns", 0)
            if at and not native["at_ns"] <= at <= at + stages[f"{stage}_ns"] <= native["at_ns"] + native["total_ns"]:
                raise ValueError("native stage falls outside sample")
    return records


def quantiles(ns):
    ns = sorted(ns)
    return {"count": len(ns), **{f"p{p}_ms": round(ns[(len(ns) * p + 99) // 100 - 1] / 10**6, 6)
                               for p in (50, 95, 99)}} if ns else {"count": 0}


def analyze(lines):
    guest, host, summaries, bad, malformed = collect(lines)
    frames = []
    issues = Counter()
    for key in sorted(guest.keys() | host.keys()):
        if key in bad:
            issues["duplicate_key_or_span"] += 1
            continue
        if key not in guest:
            issues["host_only_key"] += 1
            continue
        try:
            g = guest_row(guest[key])
        except ValueError:
            issues["invalid_guest_frame"] += 1
            continue
        try:
            h = host_rows(host.get(key, {}))
        except ValueError:
            issues["invalid_host_frame"] += 1
            h = {}
        expected = {"acquire", "job", "native", "native_stages"}
        missing = sorted(expected - h.keys())
        if not h:
            issues["guest_only_frame"] += 1
        elif missing:
            issues["partial_host_frame"] += 1
        frames.append({"key": f"{key:016x}", "pid": key >> 32, "guest": g, "host": h, "missing_host_spans": missing})
    grouped = defaultdict(list)
    for f in frames:
        g = f["guest"]
        if g["result"] == 0 and not (g["flags"] & 1) and g["stages_ns"]["wire_present"] is not None:
            grouped[(f["pid"], g["object"], g["interval"])].append(g)
    stats = []
    for (pid, obj, interval), group in sorted(grouped.items()):
        stats.append({"pid": pid, "object": obj, "interval": interval,
                      "present_cpu": quantiles(g["total_ns"] for g in group),
                      "guest_stages": {s: quantiles(g["stages_ns"][s] for g in group if g["stages_ns"][s] is not None)
                                       for s in STAGES}})
    return frames, {"frames": len(frames), "all_host_spans": sum(not f["missing_host_spans"] for f in frames),
                    "malformed_lines": malformed, "issues": dict(issues), "retention": summaries, "groups": stats}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="one VM's copied vmm.log, after the app and host connection close")
    parser.add_argument("--frames", action="store_true", help="include every retained frame instead of just the slowest")
    args = parser.parse_args()
    with args.log.open(encoding="utf-8", errors="replace") as stream:
        frames, summary = analyze(stream)
    if args.frames:
        summary["rows"] = frames
    else:
        candidates = (f for f in frames if not f["guest"]["result"] and f["guest"]["stages_ns"]["wire_present"] is not None)
        summary["slowest_present"] = sorted(candidates, key=lambda f: f["guest"]["total_ns"], reverse=True)[:5]
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
