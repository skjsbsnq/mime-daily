#!/usr/bin/env python3
"""Optional public-AIA regression; see aia-chain.md for its explicit network boundary."""
import argparse
import json
import pathlib
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--build', type=pathlib.Path, required=True)
parser.add_argument('--mime', type=pathlib.Path, required=True)
parser.add_argument('--output', type=pathlib.Path, required=True)
args = parser.parse_args()
source = pathlib.Path(__file__).resolve().parents[2]
out = args.output.resolve()
out.mkdir(exist_ok=False)
results = []
for arch, target in [('x64', 'x86_64-pc-windows-msvc'), ('x86', 'i686-pc-windows-msvc')]:
    obj = out / ('aia-chain-' + arch + '.obj')
    exe = out / ('aia-chain-' + arch + '.exe')
    subprocess.run(['clang', '--target=' + target, '-std=c23', '-ffreestanding',
                    '-fno-stack-protector', '-mno-stack-arg-probe', '-O1',
                    '-I', str(source / 'guest/include'), '-I', str(source / 'guest/rtl'),
                    '-c', str(source / 'tests/compat/aia-chain.c'), '-o', str(obj)], check=True)
    subprocess.run(['lld-link', '/entry:mainCRTStartup', '/subsystem:console', '/nodefaultlib',
                    '/out:' + str(exe), str(obj)] +
                   [str(args.build.resolve() / 'lib' / arch / (lib + '.lib'))
                    for lib in ['kernel32', 'crypt32', 'cryptnet']], check=True)
    p = subprocess.run([str(args.mime.resolve()), 'run', str(exe)], capture_output=True,
                       text=True, timeout=90)
    (out / (arch + '.log')).write_text(p.stdout + p.stderr)
    results.append({'arch': arch, 'exit': p.returncode,
                    'pass': p.returncode == 0 and 'PUBLIC AIA CACHE PROBE PASS' in p.stdout})
    print(arch + ': ' + ('PASS' if results[-1]['pass'] else 'FAIL'), flush=True)
(out / 'results.json').write_text(json.dumps(results, indent=2))
raise SystemExit(0 if all(r['pass'] for r in results) else 1)
