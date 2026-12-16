#!/usr/bin/env python3
"""Exercise guest D3D recorders and Vulkan lifetimes with fake sinks, without starting a VM."""
from pathlib import Path
import subprocess
import sys

here = Path(__file__).resolve().parent
root = here.parents[1]
out = Path(sys.argv[1]).resolve()
shim = out / 'include/mime'
shim.mkdir(parents=True, exist_ok=True)
# Keep Windows integer widths on LP64 hosts, as in batch14-storage-host.py.
nt = (root / 'guest/include/mime/nt.h').read_text()
nt = nt.replace('typedef long LONG,', 'typedef int LONG,')
nt = nt.replace('typedef unsigned long ULONG,', 'typedef unsigned int ULONG,')
nt = nt.replace('typedef unsigned long long ULONGLONG,', 'typedef uint64_t ULONGLONG,')
(shim / 'nt.h').write_text(nt)

# Only the queue submission section is needed. The unrelated COM vtables keep
# the Windows fence worker and swap chain entry points alive in ASan builds.
queue = (root / 'guest/d3d12/queue.c').read_text()
start = queue.index('static BOOL submit(')
end = queue.index('static HRESULT STDMETHODCALLTYPE queue_query(', start)
(shim / 'u3-queue.inc').write_text(f'#line {queue.count(chr(10), 0, start) + 1} "queue.c"\n' + queue[start:end])

for api in ('d3d11', 'd3d12', 'vulkan-1'):
    name = f'u3-{api}-sync-host'
    subprocess.run(['clang', '-std=c23', '-fms-extensions', '-fshort-wchar', '-D_WIN64', '-D_WIN32', '-Wno-ignored-attributes',
                    '-g', '-O1', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer',
                    '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections', '-I', out / 'include',
                    '-I', root / 'guest/include', '-I', root / 'include', '-I', root / 'guest/rtl',
                    '-I', root / 'guest/lib', '-I', root / 'third_party/khronos', '-I', root / 'guest' / api,
                    '-I', root / 'gen/vulkan',
                    here / (name + '.c'), '-o', out / name], check=True)
    subprocess.run([out / name], check=True, timeout=20)
