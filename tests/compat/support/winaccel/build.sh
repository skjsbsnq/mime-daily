#!/usr/bin/env bash
# Build the native import fixture. The SCM client expects the test driver in System32\drivers.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../../../.." && pwd)
build=$(realpath "$1")
out=$(realpath -m "$2")
arch=${3:-x64}
case "$arch" in
    x64) triple=x86_64-pc-windows-msvc; kernel=(-mno-red-zone) ;;
    arm64) triple=aarch64-pc-windows-msvc; kernel=() ;;
    *) exit 2 ;;
esac

mkdir -p "$out"
cd "$out"
common=(--target="$triple" -std=c23 -O2 -ffreestanding -fshort-wchar -fno-stack-protector
        -I"$src/include" -I"$src/guest/include" -I"$src/guest/rtl")
clang "${common[@]}" "${kernel[@]}" -c "$here/driver.c" -o driver.obj
lld-link /nodefaultlib /driver /subsystem:native /entry:DriverEntry /out:MimeWinAccelContract.sys \
    driver.obj "$build/lib/winaccel.lib"
clang "${common[@]}" -c "$here/client.c" -o client.obj
lld-link /nodefaultlib /subsystem:console /entry:mainCRTStartup /out:winaccel-client.exe client.obj \
    "/libpath:$build/lib/$arch" kernel32.lib advapi32.lib msvcrt.lib
