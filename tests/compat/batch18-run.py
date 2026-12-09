#!/usr/bin/env python3
"""Run the Batch18 end-to-end contracts only in a newly isolated XDG runtime."""
import argparse
import json
import os
from pathlib import Path
import re
import selectors
import shutil
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
ARCHES = {"x64": "x86_64-pc-windows-msvc", "x86": "i686-pc-windows-msvc"}


def compile_pe(name, libraries, arch, build, output):
    exe = output / f"{name}-{arch}.exe"
    obj = exe.with_suffix(".obj")
    includes = [ROOT / "include", ROOT / "guest/include", ROOT / "guest/rtl"]
    subprocess.run(["clang", "--target=" + ARCHES[arch], "-std=c23", "-ffreestanding", "-O1",
                    "-fno-stack-protector", "-mno-stack-arg-probe", "-fasynchronous-unwind-tables",
                    *["-I" + str(p) for p in includes], "-c", HERE / (name + ".c"), "-o", obj], check=True)
    subprocess.run(["lld-link", "/entry:mainCRTStartup", "/subsystem:console", "/nodefaultlib",
                    "/out:" + str(exe), obj, *[build / "lib" / arch / (x + ".lib") for x in (*libraries, "msvcrt")]], check=True)
    return exe


def vmm_pids():
    p = subprocess.run(["pgrep", "-f", "^mime-vmm$"], stdout=subprocess.PIPE, text=True)
    return [int(x) for x in p.stdout.split()]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build", type=Path, required=True)
    p.add_argument("--mime", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--genuine-cache", type=Path, required=True,
                   help="Existing Mime cache directory (the genuine subdirectory is copied; no new DLLs downloaded)")
    p.add_argument("--legacy-only", action="store_true")
    p.add_argument("--bits-only", action="store_true")
    p.add_argument("--skip-notify", action="store_true", help="Diagnostic comparison only; not full acceptance")
    args = p.parse_args()
    if vmm_pids():
        p.error("a Mime VM is already running; this runner never stops another VM")
    args.output.mkdir(exist_ok=True, parents=True)
    work = Path(tempfile.mkdtemp(prefix="transfer-runtime-", dir=args.output))
    logs = work / "logs"
    logs.mkdir()
    # AF_UNIX's pathname limit is smaller than typical report paths.
    state = tempfile.TemporaryDirectory(prefix="mime-b18-", dir="/tmp")
    state_root = Path(state.name)
    env = {**os.environ, "XDG_DATA_HOME": str(work / "data"), "XDG_STATE_HOME": str(state_root),
           "XDG_CACHE_HOME": str(work / "cache")}
    for name in ("data", "cache/mime"):
        (work / name).mkdir(parents=True)
    source_cache = args.genuine_cache.resolve() / "genuine"
    if not any(source_cache.glob("*/*")):
        p.error("the existing genuine cache is unavailable")
    shutil.copytree(source_cache, work / "cache/mime/genuine")
    tests = {("bits", a): compile_pe("batch18-bits-contract", ["kernel32", "ole32", "shell32"], a,
                                    args.build.resolve(), work) for a in ARCHES}
    if not (args.legacy_only or args.bits_only):
        for a in ARCHES:
            tests[("do", a)] = compile_pe("batch18-do-contract", ["kernel32", "ole32", "oleaut32", "shell32"],
                                          a, args.build.resolve(), work)
    if vmm_pids():
        p.error("a Mime VM started while the fixtures were compiling")
    mime = str(args.mime.resolve())
    statuses = []
    run_id = 0

    def run(log, *cmd, timeout=80, require_pass=False):
        nonlocal run_id
        run_id += 1
        try:
            r = subprocess.run([mime, *cmd], env=env, text=True, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, timeout=timeout, errors="replace")
            text = r.stdout
            code = r.returncode
        except subprocess.TimeoutExpired as exc:
            text = (exc.stdout or b"").decode(errors="replace") + "\nTIMEOUT\n"
            code = -1
        (logs / f"{run_id:02d}-{log}.txt").write_text(text)
        ok = code == 0 and (not require_pass or "REGRESSION PASS" in text and "FAIL " not in text)
        statuses.append({"case": log, "code": code, "pass": ok})
        print(f"{log}: {'PASS' if ok else 'FAIL'}", flush=True)
        if not ok:
            print(text[-1500:], flush=True)
        return ok, text

    def owns_vm():
        prefix = ("XDG_DATA_HOME=" + env["XDG_DATA_HOME"]).encode()
        for pid in vmm_pids():
            try:
                if prefix in Path(f"/proc/{pid}/environ").read_bytes().split(b"\0"):
                    return True
            except FileNotFoundError:
                continue
        return False

    def boot(log):
        if vmm_pids():
            raise RuntimeError("another VM appeared before the isolated boot")
        if not run(log, "up")[0] or not owns_vm():
            raise RuntimeError("isolated VM identity did not match")
        if not run("loopback-only", "config", "set", "internet", "off")[0]:
            raise RuntimeError("failed to select loopback-only networking")

    def stop(log):
        if owns_vm():
            if not run(log, "down", timeout=40)[0]:
                raise RuntimeError("isolated VM did not stop")
            vmm_log = state_root / "mime/vmm.log"
            if vmm_log.exists():
                shutil.copy2(vmm_log, logs / f"{run_id:02d}-{log}-vmm.log")

    def pe(family, arch, mode, *extra):
        return run(f"{family}-{arch}-{mode}", "run", str(tests[family, arch]), mode, *extra, require_pass=True)

    fixture_log = (logs / "loopback-http.log").open("w")
    with subprocess.Popen([sys.executable, "-I", HERE / "batch18-http-fixture.py"], stdout=subprocess.PIPE,
                          stderr=fixture_log, text=True) as fixture:
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(fixture.stdout, selectors.EVENT_READ)
                if not selector.select(10):
                    raise RuntimeError("loopback fixture did not report a port")
                line = fixture.stdout.readline()
            port = re.fullmatch(r"BITS_HTTP_PORT=(\d+)\s*", line)
            if not port:
                raise RuntimeError(f"loopback fixture failed: {line.strip()}")
            port = port[1]
            boot("cold-boot")
            for arch in ARCHES:
                pe("bits", arch, "legacy", port)
            if not args.legacy_only:
                for first, second in (("x64", "x86"), ("x86", "x64")):
                    passed, text = pe("bits", first, "create", port)
                    id = re.search(r"\{[0-9a-fA-F-]{36}\}", text)
                    if not passed or not id:
                        continue
                    pe("bits", second, "read", port, id[0])
                    stop(f"restart-{first}-down")
                    boot(f"restart-{first}-up")
                    pe("bits", second, "resume", port, id[0], *([] if args.skip_notify else ["notify"]))
                for arch in ARCHES:
                    for mode in ("cancel", "upload"):
                        pe("bits", arch, mode, port)
                    if not args.bits_only:
                        run(f"do-{arch}-origin", "run", str(tests["do", arch]), port, require_pass=True)
        finally:
            fixture.terminate()
            stdout, _ = fixture.communicate(timeout=5)
            (logs / "loopback-http-results.txt").write_text(stdout)
            try:
                stop("final-down")
            finally:
                (logs / "results.json").write_text(json.dumps(statuses, indent=2) + "\n")
                print(f"Evidence: {logs}", flush=True)
    fixture_log.close()
    if not statuses or not all(x["pass"] for x in statuses):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
