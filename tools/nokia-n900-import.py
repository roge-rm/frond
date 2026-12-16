#!/usr/bin/env python3
"""Prepare a Nokia N900 machine folder from PR1.3 combined and PR1.2 Vanilla FIASCO images."""

import argparse
import ctypes
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import secrets
import struct
from subprocess import CalledProcessError
from tempfile import TemporaryDirectory
from tarfile import TarError
import zlib

from nokia_fiasco import cal_record, read_header, read_image_records, validate_zimage
from nokia_n900_emmc import build_emmc

COMBINED = b"RX-51_2009SE_20.2010.36-2_PR_MR0"
COMBINED_SHA256 = "5c4140e5d45de86011a27a258d916280ab32d98277a986f68140a8f3b8802664"
VANILLA = b"RX-51_2009SE_10.2010.13-2.VANILLA"
VANILLA_SHA256 = "be0a1c9fde0ccc281ef5337fdb31ea35332d32a51b40200fbff63803dc7fb5f0"

PAGE_DATA = 2048
PAGE_SPARE = 64
PAGES_PER_BLOCK = 64
BLOCK_DATA = PAGE_DATA * PAGES_PER_BLOCK
FLASH_DATA = 256 * 1024 * 1024
ERASED_BLOCK = b"\xff" * (PAGES_PER_BLOCK * (PAGE_DATA + PAGE_SPARE))
BOOT_IMAGES = {b"2nd", b"xloader", b"secondary"}
OS_IMAGES = {b"kernel", b"rootfs", b"cmt-2nd", b"cmt-algo", b"cmt-mcusw"}
PRODUCT = b"RX-51"
DEFAULT_REVISION = "2101"
RD_FLAGS = "master,no-omap-wd,no-ext-wd,no-lifeguard-reset,serial-console"
KERNEL_CMDLINE = (
    "init=/sbin/preinit ubi.mtd=rootfs root=ubi0:rootfs rootfstype=ubifs "
    "rootflags=bulk_read,no_chk_data_crc rw console=ttyMTD,log console=tty0 "
    "snd-soc-rx51.hp_lim=42 snd-soc-tlv320aic3x.hp_dac_lim=6"
)

# The six Maemo 5 OMAP_TAG_PARTITION entries, including empty initfs.
PARTITIONS = (
    ("bootloader", 0x000000, 0x020000, 0x400),
    ("config",     0x020000, 0x060000, 0),
    ("log",        0x080000, 0x040000, 0),
    ("kernel",     0x0c0000, 0x200000, 0),
    ("initfs",     0x2c0000, 0x200000, 0),
    ("rootfs",     0x4c0000, FLASH_DATA - 0x4c0000, 0),
)
SECONDARY_OFFSET = 0x4000


def stock_package(source, size, digest):
    with source.open("rb") as stream:
        data = memoryview(stream.read(size + 1))
    if len(data) != size or sha256(data).hexdigest() != digest:
        raise ValueError(f"unexpected stock N900 package size or SHA-256: {source}")
    return data


def one_record(metadata, tag):
    values = [value for number, value in metadata if number == tag]
    if len(values) != 1:
        raise ValueError(f"expected one FIASCO section of type 0x{tag:02x}")
    return values[0]


def version(metadata):
    return one_record(metadata, 0x31).rstrip(b"\0").decode("ascii")


def revisions(metadata):
    data = one_record(metadata, 0x32)
    if data[:16].rstrip(b"\0") != PRODUCT or len(data) <= 16 or len(data) % 8:
        raise ValueError("invalid RX-51 FIASCO device group")
    group = [entry.rstrip(b"\0").decode("ascii") for (entry,) in struct.iter_unpack("8s", data[16:])]
    if any(not re.fullmatch(r"[0-9]{4}", entry) for entry in group) or len(set(group)) != len(group):
        raise ValueError("invalid RX-51 FIASCO hardware revision group")
    return group


def component(kind, payload, metadata, offset):
    return {"type": kind.decode(), "size": len(payload), "offset": offset,
            "version": version(metadata), "sha256": sha256(payload).hexdigest()}


def read_combined(data, hardware):
    headers, offset = read_header(data)
    if one_record(headers, 0x31) != COMBINED + b"\0":
        raise ValueError("expected the Nokia N900 PR1.3 combined package")
    selected = {}
    components = []
    group = None
    for kind, payload, metadata, start in read_image_records(data, offset):
        entry = component(kind, payload, metadata, start)
        if kind in BOOT_IMAGES:
            entry["hardware_revisions"] = revisions(metadata)
            if hardware in entry["hardware_revisions"]:
                if group is not None and entry["hardware_revisions"] != group:
                    raise ValueError("RX-51 bootloader components disagree on their hardware group")
                group = entry["hardware_revisions"]
                if kind in selected:
                    raise ValueError(f"duplicate RX-51 bootloader component {kind!r}")
                selected[kind] = payload
        elif kind in OS_IMAGES and kind not in selected:
            selected[kind] = payload
        else:
            raise ValueError(f"unexpected or duplicate RX-51 FIASCO component {kind!r}")
        components.append(entry)
    if selected.keys() != BOOT_IMAGES | OS_IMAGES:
        raise ValueError(f"missing RX-51 firmware or bootloader for hardware revision {hardware}")
    validate_zimage(selected[b"kernel"])
    validate_ubi(selected[b"rootfs"])
    return selected, components, group


def ubi_crc(data):
    return zlib.crc32(data) ^ 0xffffffff


def validate_ubi(root):
    if len(root) % BLOCK_DATA or len(root) < 3 * BLOCK_DATA:
        raise ValueError("invalid RX-51 UBI image size")
    layout = 0x7fffefff
    for index, offset in enumerate(range(0, len(root), BLOCK_DATA)):
        ec = root[offset:offset + 64]
        vid = root[offset + 512:offset + 576]
        expected = (layout, index) if index < 2 else (0, index - 2)
        if (bytes(ec[:5]) != b"UBI#\x01" or struct.unpack_from(">II", ec, 16) != (512, 2048)
                or bytes(vid[:6]) != b"UBI!\x01\x01" or struct.unpack_from(">II", vid, 8) != expected
                or ubi_crc(ec[:60]) != struct.unpack_from(">I", ec, 60)[0]
                or ubi_crc(vid[:60]) != struct.unpack_from(">I", vid, 60)[0]):
            raise ValueError(f"invalid RX-51 UBI header in erase block {index}")
    for offset in (PAGE_DATA, BLOCK_DATA + PAGE_DATA):
        record = root[offset:offset + 172]
        if (bytes(record[16:22]) != b"rootfs" or struct.unpack_from(">H", record, 14)[0] != 6
                or ubi_crc(record[:168]) != struct.unpack_from(">I", record, 168)[0]):
            raise ValueError("invalid RX-51 UBI rootfs volume record")
    offset = 2 * BLOCK_DATA + PAGE_DATA
    sb = root[offset:offset + 4096]
    magic, crc, length = struct.unpack_from("<II8xI", sb)
    if magic != 0x06101831 or length != len(sb) or ubi_crc(sb[8:]) != crc:
        raise ValueError("invalid RX-51 UBIFS superblock")


def read_vanilla(data):
    _, offset = read_header(data)
    records = list(read_image_records(data, offset))
    if len(records) != 1:
        raise ValueError("expected one Vanilla eMMC component")
    kind, payload, metadata, offset = records[0]
    if kind != b"mmc" or version(metadata) != VANILLA.decode():
        raise ValueError("expected the Nokia N900 PR1.2 Vanilla eMMC package")
    layout = one_record(metadata, 0x33).decode("ascii")
    extents = [value for tag, value in metadata if tag == 0x34]
    if len(extents) != 2 or len(extents[0]) != 22 or len(extents[1]) != 16:
        raise ValueError("invalid Vanilla extent table")
    fat_start, fat_size, prefix = struct.unpack(">QQ6s", extents[0])
    home_start, home_size = struct.unpack(">QQ", extents[1])
    if (prefix != b"mydocs" or fat_start != 0 or not 0 < fat_size == home_start
            or not home_size or home_start + home_size != len(payload)):
        raise ValueError("invalid Vanilla MyDocs or home extent")
    entry = component(kind, payload, metadata, offset)
    entry["layout"] = layout
    entry["extents"] = [
        {"name": "mydocs", "offset": offset + fat_start, "size": fat_size},
        {"name": "home_tar", "offset": offset + home_start, "size": home_size},
    ]
    return payload[:fat_size], payload[home_start:], entry


def local_radio_address():
    address = bytearray(secrets.token_bytes(6))
    address[0] = (address[0] & 0xfc) | 2
    return bytes(address)


def radio_cal_records(bluetooth, wlan):
    # Stock libsysinfo reads a row count at 0x94 and reversed addresses
    # from the named 40-byte ESN rows at 0x98.
    identities = ((b"bt_id", bluetooth), (b"wlan_id", wlan))
    npc = bytearray(0x118 + len(identities) * 0x28)
    struct.pack_into("<I", npc, 0x94, len(identities))
    for index, (name, address) in enumerate(identities):
        struct.pack_into("<8s6s", npc, 0x98 + index * 0x28, name, address[::-1])
    # Sysinfo loads all three records before publishing the radio settings.
    # Use the stock FCC 75 us radio profile for the virtual FM transmitter.
    ccc = bytearray(0x178)
    ccc[0x20] = 1
    struct.pack_into("<IIIIIHH", ccc, 0x160, 0, 12, 0, 1, 4, 3, 5)
    return cal_record(b"cert-npc", npc) + cal_record(b"cert-ccc", ccc) + cal_record(b"cert-hwc", bytes(0xd4))


def write_onenand(folder, images, hardware, radio_config):
    if len(images[b"xloader"]) > SECONDARY_OFFSET:
        raise ValueError("RX-51 X-Loader exceeds its NOLO allocation")
    boot = bytes(images[b"xloader"]).ljust(SECONDARY_OFFSET, b"\xff") + bytes(images[b"secondary"])
    # RX-51 NOLO scans two interchangeable config blocks followed by the
    # user block. The optional write-once CAL region is in OneNAND OTP.
    system = cal_record(b"product", PRODUCT + b"\0") + radio_config
    system = system.ljust(BLOCK_DATA, b"\xff")
    user = cal_record(b"hw-ver", hardware.encode("ascii"), user=True)
    user += cal_record(b"r&d_mode", RD_FLAGS.encode("ascii") + b"\0", user=True)
    regions = {"bootloader": boot, "config": system + system + user,
               "kernel": images[b"kernel"], "rootfs": images[b"rootfs"]}
    digest = sha256()
    with (folder / "onenand.bin").open("wb") as output:
        for name, _, size, _ in PARTITIONS:
            contents = regions.get(name, b"")
            if len(contents) > size:
                raise ValueError(f"RX-51 {name} exceeds its OneNAND partition")
            for offset in range(0, size, BLOCK_DATA):
                block = contents[offset:offset + BLOCK_DATA]
                raw = ERASED_BLOCK
                if block:
                    raw = bytearray(ERASED_BLOCK)
                    for page in range(0, len(block), PAGE_DATA):
                        raw_offset = page + page // PAGE_DATA * PAGE_SPARE
                        chunk = block[page:page + PAGE_DATA]
                        raw[raw_offset:raw_offset + len(chunk)] = chunk
                output.write(raw)
                digest.update(raw)
    (folder / "onenand-otp.bin").write_bytes(ERASED_BLOCK)
    return digest.hexdigest()


def write_flash(folder, source, hardware):
    data = stock_package(source, 200174197, COMBINED_SHA256)
    images, components, group = read_combined(data, hardware)
    (folder / "kernel.zImage").write_bytes(images[b"kernel"])
    (folder / "partitions.txt").write_text(
        "".join(f"{name} 0x{start:x} 0x{size:x} 0x{mask:x}\n" for name, start, size, mask in PARTITIONS),
        encoding="ascii",
    )
    bluetooth, wlan = local_radio_address(), local_radio_address()
    while wlan == bluetooth:
        wlan = local_radio_address()
    return {
        "device": "nokia-n900",
        "product": PRODUCT.decode(),
        "hardware_revision": hardware,
        "hardware_revision_group": group,
        "release": COMBINED.decode(),
        "fiasco_sha256": COMBINED_SHA256,
        "components": components,
        "onenand_sha256": write_onenand(folder, images, hardware, radio_cal_records(bluetooth, wlan)),
        "onenand_otp_sha256": sha256(ERASED_BLOCK).hexdigest(),
        "geometry": {"data_bytes": FLASH_DATA, "page_data_bytes": PAGE_DATA,
                     "page_spare_bytes": PAGE_SPARE, "pages_per_block": PAGES_PER_BLOCK},
        "partitions": [
            {"name": name, "offset": start, "size": size, "mask": mask}
            for name, start, size, mask in PARTITIONS
        ],
        "loader_offsets": {"xloader": 0, "secondary": SECONDARY_OFFSET},
        "synthetic_cal": {"r&d_mode": RD_FLAGS, "otp_erased": True,
                          "bluetooth_address": bluetooth.hex(":"), "wlan_address": wlan.hex(":")},
        "boot": {
            "cmdline": KERNEL_CMDLINE,
            "version_tags": {"product": PRODUCT.decode(), "hw-build": hardware,
                             "nolo": "1.4.14", "boot-mode": "normal"},
        },
    }


def install_new_folder(folder, destination):
    # A second importer or an existing empty directory must keep its output.
    libc = ctypes.CDLL(None, use_errno=True)
    rename_noreplace = getattr(libc, "renameat2", None)
    if rename_noreplace is None:
        raise OSError("atomic import requires Linux renameat2")
    at_fdcwd = -100
    rename_no_replace = 1
    if rename_noreplace(at_fdcwd, os.fsencode(folder), at_fdcwd, os.fsencode(destination), rename_no_replace):
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error), destination)


def import_firmware(combined, vanilla, destination, hardware):
    if destination.exists() or destination.is_symlink():
        raise FileExistsError(f"machine folder already exists: {destination}")
    with TemporaryDirectory(dir=destination.parent, prefix=".nokia-n900-") as directory:
        folder = Path(directory)
        manifest = write_flash(folder, combined, hardware)
        data = stock_package(vanilla, 262090105, VANILLA_SHA256)
        fat, home, entry = read_vanilla(data)
        manifest["emmc"] = build_emmc(folder, fat, home)
        manifest["emmc"].update(fiasco_sha256=VANILLA_SHA256, component=entry)
        (folder / "firmware.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        for path in folder.iterdir():
            path.chmod(0o600)
        install_new_folder(folder, destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("combined", type=Path, help="stock N900 PR1.3 combined FIASCO image")
    parser.add_argument("vanilla", type=Path, help="stock N900 PR1.2 Vanilla eMMC FIASCO image")
    parser.add_argument("machine_folder", type=Path, help="new directory for the direct-boot files")
    parser.add_argument("--hardware-revision", default=DEFAULT_REVISION, help="RX-51 revision (default: %(default)s)")
    args = parser.parse_args()
    try:
        import_firmware(args.combined, args.vanilla, args.machine_folder, args.hardware_revision)
    except (OSError, ValueError, TarError, CalledProcessError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    main()
