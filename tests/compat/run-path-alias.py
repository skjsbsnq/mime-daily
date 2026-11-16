#!/usr/bin/env python3
"""Host-only path identity regression; never starts a VM or accesses the daily drive.

  python3 -I tests/compat/run-path-alias.py
  python3 -I tests/compat/run-path-alias.py --source /path/to/old/paths.c

Compiles the production path mapper with ASan/UBSan; only mount discovery and
allocation are supplied by the fixture. Tests both a symlinked C root and an
ordinary directory. All fixture files live in a fresh temporary directory.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=root / 'host/paths.c')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='mime-path-alias-') as directory:
        temp = Path(directory)
        actual = temp / 'actual-drive'
        actual.mkdir()
        alias = temp / 'drive_c'
        alias.symlink_to(actual, target_is_directory=True)
        binary = temp / 'test-path-alias'
        subprocess.run([
            'clang', '-std=c23', '-D_GNU_SOURCE', '-g', '-O1',
            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
            '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
            '-I' + str(root / 'host'), '-I' + str(root / 'include'),
            str(root / 'tests/compat/path-alias-host.c'), str(args.source.resolve()),
            '-o', str(binary),
        ], check=True)
        env = {**os.environ, 'ASAN_OPTIONS': 'detect_leaks=1:halt_on_error=1',
               'UBSAN_OPTIONS': 'halt_on_error=1'}
        for label, first in [('symlink', alias), ('ordinary', actual)]:
            print('CASE', label, flush=True)
            subprocess.run([str(binary), str(first), str(actual)], env=env, check=True, timeout=10)


if __name__ == '__main__':
    main()
