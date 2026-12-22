#!/usr/bin/env bash
# Build the kernel device-property regression driver and its SCM clients using the candidate's import libraries.
# The driver must be in the guest's admitted image set (for example the ROM of a private acceptance kernel).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../../../.." && pwd)
build=$(realpath "$1")
out=$(realpath -m "$2")
mkdir -p "$out"
cd "$out"
common=(-std=c2x -O2 -ffreestanding -fshort-wchar -fno-stack-protector
        -I"$src/include" -I"$src/guest/include" -I"$src/guest/rtl")
clang --target=x86_64-pc-windows-msvc "${common[@]}" -mno-red-zone -c "$here/driver.c" -o driver.obj
lld-link /nodefaultlib /driver /subsystem:native /entry:DriverEntry /out:MimePnpPropertyTest.sys \
    driver.obj "$build/lib/ntoskrnl.lib"
for arch in x64 x86; do
    triple=x86_64
    if [[ "$arch" == x86 ]]; then triple=i686; fi
    clang --target="$triple-pc-windows-msvc" "${common[@]}" -c "$here/client.c" -o "client-$arch.obj"
    lld-link /nodefaultlib /subsystem:console /entry:mainCRTStartup "/out:client-$arch.exe" "client-$arch.obj" \
        "/libpath:$build/lib/$arch" kernel32.lib advapi32.lib msvcrt.lib
done
