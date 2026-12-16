#!/bin/bash
set -euo pipefail

if [ "$#" -ne 2 ]; then
    echo "usage: $0 EXTRACTED_FREMANTLE_ROOT OUTPUT" >&2
    exit 2
fi
src="$(cd "$(dirname "$0")" && pwd)"
root="$(realpath "$1")"
out="$(realpath -m "$2")"
cc="${ARMEL_CC:-arm-linux-gnueabi-gcc}"
readelf="${ARMEL_READELF:-arm-linux-gnueabi-readelf}"
objcopy="${ARMEL_OBJCOPY:-arm-linux-gnueabi-objcopy}"
headers="${GRAPHICS_HEADERS:-/usr/include}"
mkdir -p "$out/include"
for path in EGL GLES2 KHR X11; do
    test -d "$headers/$path"
    ln -sfn "$headers/$path" "$out/include/$path"
done

# Use guest DSOs to resolve references at Fremantle's symbol versions.
cflags=(-std=gnu11 -O2 -fPIC -marm -march=armv7-a -mfloat-abi=soft -U_TIME_BITS -U_FILE_OFFSET_BITS -Wall -Wextra -Werror -I"$out/include")
libs=("$root/lib/libc.so.6" "$root/lib/libpthread.so.0" "$root/lib/ld-linux.so.3" -lgcc)
paths=(-Wl,-rpath-link,"$root/lib" -Wl,-rpath-link,"$root/usr/lib")
shared=(-shared -nostdlib -Wl,--no-undefined '-Wl,-rpath,$ORIGIN')
"$cc" "${cflags[@]}" "${shared[@]}" -Wl,-soname,libfrond-gpu.so.1 \
    "$src/guest_client.c" "${paths[@]}" "${libs[@]}" -o "$out/libfrond-gpu.so.1"
"$cc" "${cflags[@]}" "${shared[@]}" -Wl,-soname,libGLESv2.so \
    "$src/guest_gles.c" "$out/libfrond-gpu.so.1" "${paths[@]}" "${libs[@]}" -o "$out/libGLESv2.so"
"$cc" "${cflags[@]}" "${shared[@]}" -Wl,-soname,libEGL.so \
    "$src/guest_egl.c" "$out/libfrond-gpu.so.1" "$out/libGLESv2.so" "$root/usr/lib/libX11.so.6" \
    "${paths[@]}" "${libs[@]}" -o "$out/libEGL.so"
"$cc" "${cflags[@]}" -nostdlib -no-pie -Wl,--dynamic-linker,/lib/ld-linux.so.3 \
    "$("$cc" -print-file-name=crt1.o)" "$src/guest_daemon.c" "${paths[@]}" "${libs[@]}" -o "$out/frond-gpu"
# Debian's startup object carries its own newer kernel note. The guest supplies libc.
"$objcopy" --remove-section=.note.ABI-tag "$out/frond-gpu"

for file in "$out/libfrond-gpu.so.1" "$out/libGLESv2.so" "$out/libEGL.so" "$out/frond-gpu"; do
    "$readelf" -h "$file" | grep -q 'Version5 EABI, soft-float ABI'
    if "$readelf" -V "$file" | grep -Eq 'GLIBC_(2\.[6-9]|2\.[1-9][0-9])'; then
        echo "A symbol in ${file##*/} requires a glibc after Fremantle's 2.5" >&2
        exit 1
    fi
done
