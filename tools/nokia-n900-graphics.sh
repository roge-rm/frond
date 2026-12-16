#!/bin/bash
set -euo pipefail

if [ "$#" -ne 3 ]; then
    echo "usage: $0 PREPARED_MACHINE FBDEV_MODULE NEW_MACHINE" >&2
    exit 2
fi
repo="$(cd "$(dirname "$0")/.." && pwd)"
machine="$(realpath -- "$1")"
driver="$(realpath -- "$2")"
if [[ -e $3 || -L $3 ]]; then
    echo "Output already exists: $3" >&2
    exit 2
fi
output="$(realpath -m -- "$3")"
printf '%s  %s\n' f08a312bb60ea08888577d21c8ce5a205bdd19ed3dde79ccb6ca6e1e0f868016 "$driver" | sha256sum -c
for file in onenand.bin kernel.zImage onenand-otp.bin partitions.txt firmware.json emmc.img; do
    test -f "$machine/$file"
done
work="$(mktemp -d "$(dirname "$output")/.n900-overlay.XXXXXXXX")"
trap 'rm -rf -- "$work"' EXIT
umask 077

# Copy the stock primary partition's data pages without altering the source flash.
python3 - "$machine/onenand.bin" "$work/stock.ubi" <<'PY'
from pathlib import Path
import sys

source, dest = map(Path, sys.argv[1:])
with source.open("rb") as flash, dest.open("xb") as image:
    flash.seek(0x4C0000 // 2048 * 2112)
    for _ in range(0xFB40000 // 2048):
        page = flash.read(2112)
        if len(page) != 2112:
            raise SystemExit("Truncated RX-51 OneNAND")
        image.write(page[:2048])
PY

# Preserve source file owners, modes, symlinks and device nodes in the rebuilt UBIFS.
prebuilt=${FROND_N900_PREBUILT_GUEST:-}
if [[ -n $prebuilt ]]; then prebuilt="$(realpath -- "$prebuilt")"; fi
fakeroot -- bash -euo pipefail -s -- "$work" "$repo/core/src/uarm/maemo-gpu/build-guest.sh" "$driver" "$prebuilt" <<'BUILD'
work="$1"
build_guest="$2"
driver="$3"
guest="$4"
if [[ -z $guest ]]; then guest="$work/guest-gpu"; fi
ubireader_extract_files -k -x -o "$work/extracted" "$work/stock.ubi" >"$work/extract.log" 2>&1
if grep -q ' Fail:' "$work/extract.log"; then
    cat "$work/extract.log" >&2
    exit 1
fi
root="$work/extracted/0/rootfs"
test -f "$root/etc/event.d/sgx"
test -f "$root/etc/event.replace.d/sgx"
if [[ "$guest" == "$work/guest-gpu" ]]; then "$build_guest" "$root" "$guest"; fi

install -m 0755 "$guest/frond-gpu" "$root/usr/sbin/frond-gpu"
install -m 0755 "$guest/libfrond-gpu.so.1" "$root/usr/lib/libfrond-gpu.so.1"
install -m 0755 "$guest/libEGL.so" "$root/usr/lib/libEGL.so"
install -m 0755 "$guest/libGLESv2.so" "$root/usr/lib/libGLESv2.so"
install -m 0644 "$driver" "$root/usr/lib/xorg/modules/drivers/fbdev_drv.so"
cat >>"$root/etc/X11/xorg.conf" <<'XORG'

Section "Device"
    Identifier "Frond framebuffer"
    Driver "fbdev"
    Option "fbdev" "/dev/fb0"
    Option "ShadowFB" "false"
EndSection
XORG
cat >"$root/etc/event.d/sgx" <<'UPSTART'
description "Frond guest graphics"
start on started hal
stop on stopping hal
console output

exec /usr/sbin/frond-gpu

post-start script
    for attempt in 1 2 3 4 5 6 7 8 9 10; do
        [ ! -S /var/run/frond-gpu/commands ] || exit 0
        sleep 1
    done
    exit 1
end script

service
UPSTART
cat "$root/etc/event.d/sgx" >"$root/etc/event.replace.d/sgx"
/usr/sbin/mkfs.ubifs -m 2048 -e 129024 -c 1986 -j 9033728 -R 4384586 -x lzo -r "$root" -o "$work/overlay.ubifs"
BUILD

cat >"$work/overlay.ini" <<EOF_UBI
[rootfs]
mode=ubi
image=$work/overlay.ubifs
vol_id=0
vol_size=241274880
vol_type=dynamic
vol_name=rootfs
vol_flags=autoresize
EOF_UBI
/usr/sbin/ubinize -m 2048 -p 131072 -s 512 -O 512 -Q 0 -o "$work/overlay.ubi" "$work/overlay.ini"

mkdir "$work/machine"
cp --reflink=auto --sparse=always "$machine/onenand.bin" "$work/machine/onenand.bin"
python3 - "$work/overlay.ubi" "$work/machine/onenand.bin" <<'PY'
from pathlib import Path
import struct
import sys

source, dest = map(Path, sys.argv[1:])
leb_start = 2 * 131072 + 2048
with source.open("rb") as image:
    image.seek(leb_start + 80)
    version, = struct.unpack("<I", image.read(4))
    if version != 4:
        raise SystemExit(f"Expected UBIFS format 4 for Fremantle, got {version}")
    if source.stat().st_size > 0xFB40000 or source.stat().st_size % 131072:
        raise SystemExit("Overlay does not fit the RX-51 rootfs partition")
    image.seek(0)
    with dest.open("r+b") as flash:
        flash.seek(0x4C0000 // 2048 * 2112)
        spare = b"\xff" * 64
        erased = b"\xff" * 2048
        for _ in range(0xFB40000 // 2048):
            flash.write((image.read(2048) or erased) + spare)
PY
cp "$machine/kernel.zImage" "$machine/onenand-otp.bin" "$machine/partitions.txt" "$machine/firmware.json" "$work/machine/"
python3 - "$machine" "$work/machine" "$driver" <<'PY_HASH'
import hashlib
import json
from pathlib import Path
import sys

stock, overlay, driver = map(Path, sys.argv[1:])
def digest(path):
    with path.open("rb") as data:
        return hashlib.file_digest(data, "sha256").hexdigest()

info = {
    "stock_onenand_sha256": digest(stock / "onenand.bin"),
    "overlay_onenand_sha256": digest(overlay / "onenand.bin"),
    "framebuffer_ddx_sha256": digest(driver),
    "overlay_files": [
        "/etc/event.d/sgx",
        "/etc/event.replace.d/sgx",
        "/etc/X11/xorg.conf",
        "/usr/lib/libEGL.so",
        "/usr/lib/libGLESv2.so",
        "/usr/lib/libfrond-gpu.so.1",
        "/usr/lib/xorg/modules/drivers/fbdev_drv.so",
        "/usr/sbin/frond-gpu",
    ],
}
(overlay / "frond-graphics-overlay.json").write_text(json.dumps(info, indent=2) + "\n")
PY_HASH
ln -s "$machine/emmc.img" "$work/machine/emmc.img"
mv -T --no-clobber -- "$work/machine" "$output"
test ! -e "$work/machine"
