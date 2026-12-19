#!/usr/bin/env python3
"""Build and run the B1 host-side unit tests without starting a VM."""
from pathlib import Path
import subprocess
import sys

here = Path(__file__).resolve().parent
root = here.parents[1]
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
shim = out / "dns-shim"
(shim / "mime/win32").mkdir(parents=True, exist_ok=True)
(shim / "mime/win32/winbase.h").write_text(
    "#ifndef MIME_WIN32_WINBASE_H\n#define MIME_WIN32_WINBASE_H\n"
    "#include <stddef.h>\n#include <stdint.h>\n"
    "typedef unsigned char BYTE; typedef unsigned short WORD; typedef unsigned int DWORD;\n"
    "typedef long LONG; typedef void *PVOID; typedef int BOOL; typedef void *HANDLE;\n"
    "typedef size_t SIZE_T; typedef uintptr_t ULONG_PTR; typedef intptr_t INT_PTR;\n"
    "typedef unsigned long long ULONGLONG; typedef wchar_t WCHAR;\n"
    "#define TRUE 1\n#define FALSE 0\n#define HEAP_ZERO_MEMORY 8\n#define CP_UTF8 65001\n#define CP_ACP 0\n"
    "#define MIME_FIELD_AT(type, field, off) static_assert(offsetof(type, field) == (off))\n"
    "void * __cdecl HeapAlloc(HANDLE, DWORD, SIZE_T);\n"
    "BOOL __cdecl HeapFree(HANDLE, DWORD, void *);\n"
    "HANDLE __cdecl GetProcessHeap(void);\n"
    "int __cdecl MultiByteToWideChar(unsigned int, DWORD, const char *, int, WCHAR *, int);\n"
    "int __cdecl WideCharToMultiByte(unsigned int, DWORD, const WCHAR *, int, char *, int, const char *, BOOL *);\n"
    "#endif\n")
(shim / "mime/win32/winnls.h").write_text("#ifndef MIME_WIN32_WINNLS_H\n#define MIME_WIN32_WINNLS_H\n#endif\n")

def build(name, args, extra_sources=()):
    exe = out / name
    subprocess.run(["clang", *args, str(here / (name + ".c")), *[str(s) for s in extra_sources],
                    "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=30)

base = ["-std=gnu23", "-g", "-O1", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
        "-fno-omit-frame-pointer", "-I", str(root / "include"), "-I", str(root / "host"),
        "-I", str(root / "host/vmm"), "-I", str(root / "host/vulkan"), "-I", str(root / "third_party/khronos"),
        "-I", str(root / "gen"), "-I", str(root / "gen/vulkan"), "-I", str(root / "guest/include")]
build("b1-microcode-host", ["-std=gnu23", "-g", "-O1", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-fno-omit-frame-pointer",
                            "-I", str(root / "include"), "-I", str(root / "guest/include")])
build("b1-pci-host", base)
build("b1-vulkan-budget-host", base + ["-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"])
build("b1-kvm-host", base + ["-pthread", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"])
build("b1-dnsrecord-host", ["-std=gnu23", "-fms-extensions", "-fshort-wchar", "-D_WIN64", "-D_WIN32",
                            "-Wno-ignored-attributes", "-g", "-O1", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-fno-omit-frame-pointer",
                            "-I", str(shim), "-I", str(root / "guest/include"), "-I", str(root / "include"),
                            "-I", str(root / "guest/dnsapi")])
compiler_sources = sorted((root / "guest/lib/dxbc").glob("*.c")) + \
    [p for p in sorted((root / "guest/lib/dxil").glob("*.c")) if p.name != "compile.c"]
build("b1-dxil-loop-host", ["-std=gnu23", "-g", "-O1", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-fno-omit-frame-pointer",
                            "-I", str(root / "guest/lib"), "-I", str(root / "guest/lib/dxil"),
                            "-I", str(root / "third_party/SPIRV-Cross"), "-I", str(root / "include"),
                            "-I", str(root / "guest/include")], compiler_sources)
print("b1-host: PASS")
