#!/usr/bin/env bash
# Build against the candidate's import libraries. This script does not install or run the fixture.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../../../.." && pwd)
build=$(realpath "$1")
out=$(realpath -m "$2")
native=${3:-x64}
case "$native" in
    x64) driver_triple=x86_64; clients=(x64 x86) ;;
    arm64) driver_triple=aarch64; clients=(arm64 x86) ;;
    *) exit 2 ;;
esac
mkdir -p "$out"
cd "$out"
common=(-std=c23 -O2 -ffreestanding -nostdlibinc -fms-extensions -fno-stack-protector
        -I"$src/include" -I"$src/guest/include" -I"$src/guest/rtl")
clang --target="$driver_triple-pc-windows-msvc" "${common[@]}" -c "$here/driver.c" -o driver.obj
lld-link /nodefaultlib /driver /subsystem:native /entry:DriverEntry /out:MimeKernelEtwContract.sys \
    driver.obj "$build/lib/ntoskrnl.lib"
for arch in "${clients[@]}"; do
    case "$arch" in
        x64) triple=x86_64; lib="$build/lib/x64" ;;
        x86) triple=i686; lib="$build/lib/x86" ;;
        arm64) triple=aarch64; lib="$build/lib" ;;
    esac
    clang --target="$triple-pc-windows-msvc" "${common[@]}" -c "$here/client.c" -o "client-$arch.obj"
    lld-link /nodefaultlib /subsystem:console /entry:mainCRTStartup "/out:client-$arch.exe" \
        "client-$arch.obj" "/libpath:$lib" kernel32.lib advapi32.lib ntdll.lib
done
