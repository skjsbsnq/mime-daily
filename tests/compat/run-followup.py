#!/usr/bin/env python3
"""Build follow-up regressions without resubmitting the installer suite from PR #3.

No guest runs unless --run is supplied. The runner never stops an existing VM.
Host sanitizer checks and visual/network integrations have separate runners.
"""
import argparse
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
CASES = {
    'moniker-persistence': ['kernel32', 'ole32'],
    'directory-create': ['kernel32'],
    'attribute-alias': ['kernel32'],
    'debug-breakin': ['kernel32', 'ntdll'],
    'loaded-modules': ['kernel32'],
    'device-id-ex': ['kernel32'],
    'ime-description': ['kernel32', 'user32'],
    'query-debug-buffer': ['kernel32', 'ntdll'],
    'adapter-device-name': ['kernel32', 'user32'],
    'iphlpapi-startup': ['kernel32', 'ws2_32'],
    'window-style': ['kernel32', 'user32'],
    'drawtext-calc': ['kernel32', 'user32', 'gdi32'],
    'tooltip-font': ['kernel32', 'user32', 'gdi32', 'comctl32'],
    'dpi-process-default': ['kernel32', 'user32'],
    'setupapi-driver-ansi': ['kernel32', 'setupapi'],
    'smbios-layout': ['kernel32'],
    'detector-deps': ['kernel32'],
    'dwm-ordinal': ['kernel32'],
    'network-list': ['kernel32', 'ole32', 'iphlpapi'],
    'newdev-update': ['kernel32'],
    'wait-chain': ['kernel32'],
}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--run', action='store_true')
    parser.add_argument('--mime', type=Path)
    parser.add_argument('--include-known-failures', action='store_true',
                        help='Also exercise hard-error pointer/export gaps; failures are reported normally')
    args = parser.parse_args()
    if args.run:
        if not args.mime or not args.mime.is_file():
            parser.error('--run requires an existing --mime executable')
        if not Path('/proc').is_dir():
            parser.error('The runtime VM guard currently supports Linux only')
        live = subprocess.run(['pgrep', '-f', '^mime-vmm$'], capture_output=True)
        if live.returncode != 1:
            parser.error('An existing VM may be running; refusing to replace or restart it')
    build = args.build.resolve()
    output = (args.output or build / 'followup-tests').resolve()
    if output == ROOT:
        parser.error('Use an output directory rather than the source root')
    output.mkdir(parents=True, exist_ok=True)
    cases = dict(CASES)
    if args.include_known_failures:
        cases['hard-error'] = ['kernel32']
    binaries = []
    for arch, target in [('x64', 'x86_64-pc-windows-msvc'), ('x86', 'i686-pc-windows-msvc')]:
        selected = dict(cases)
        if arch == 'x64':
            selected['ums-discovery'] = ['kernel32']
        for name, libraries in selected.items():
            obj = output / (name + '-' + arch + '.obj')
            exe = obj.with_suffix('.exe')
            subprocess.run(['clang', '--target=' + target, '-std=c23', '-ffreestanding',
                            '-fno-stack-protector', '-mno-stack-arg-probe', '-O1',
                            '-I', str(ROOT / 'guest/include'), '-I', str(ROOT / 'guest/rtl'),
                            '-c', str(HERE / (name + '.c')), '-o', str(obj)], check=True)
            imports = [build / 'lib' / arch / (lib + '.lib') for lib in libraries]
            subprocess.run(['lld-link', '/entry:mainCRTStartup', '/subsystem:console', '/nodefaultlib',
                            '/out:' + str(exe), str(obj), *map(str, imports)], check=True)
            binaries.append(exe)
    print('Built', len(binaries), 'PE regressions.', flush=True)
    if not args.run:
        print('Not executed. Supply --run --mime explicitly to start a test VM.')
        return
    # Compilation may take a while: recheck immediately before the first guest run.
    if subprocess.run(['pgrep', '-f', '^mime-vmm$'], capture_output=True).returncode != 1:
        parser.error('A VM appeared during compilation; refusing to run')
    results = []
    for exe in binaries:
        result = subprocess.run([str(args.mime.resolve()), 'run', str(exe)],
                                capture_output=True, text=True, timeout=90, cwd=output)
        log = result.stdout + result.stderr
        exe.with_suffix('.log').write_text(log)
        passed = result.returncode == 0 and 'PASS' in log and 'FAIL' not in log
        results.append({'test': exe.name, 'exit': result.returncode, 'pass': passed})
        print(exe.name + ': ' + ('PASS' if passed else 'FAIL'), flush=True)
    (output / 'results.json').write_text(json.dumps(results, indent=2) + '\n')
    raise SystemExit(0 if all(r['pass'] for r in results) else 1)

if __name__ == '__main__':
    main()
