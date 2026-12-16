#!/usr/bin/env python3
"""Prepare a Nokia N800 or N810 Diablo machine folder from its FIASCO update."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory

from nokia_fiasco import cal_record, read_header, read_images, validate_payloads


PAGE_DATA = 2048
PAGE_SPARE = 64
PAGES_PER_BLOCK = 64
BLOCK_DATA = PAGE_DATA * PAGES_PER_BLOCK
FLASH_DATA = 256 * 1024 * 1024
ERASED_PAGE = b"\xff" * (PAGE_DATA + PAGE_SPARE)
ERASED_DATA = b"\xff" * BLOCK_DATA
ERASED_BLOCK = ERASED_PAGE * PAGES_PER_BLOCK
BOOT_IMAGE_TYPES = {b"2nd", b"xloader", b"secondary"}
OS_IMAGE_TYPES = {b"kernel", b"initfs", b"rootfs"}
BME_ADC_DEFAULTS = {"RX-34": (-1, 1198, 2677), "RX-44": (-2, 1169, 2200)}
RELEASES = {
    b"RX-34_DIABLO_5.2008.43-7_PR_MR0\0": ("nokia-n800", "RX-34", "1601"),
    b"RX-44_DIABLO_5.2008.43-7_PR_MR0\0": ("nokia-n810", "RX-44", "0902"),
}
# Linux 2.6.21's OneNAND layout packs the clean marker across the first free OOB bytes.
CLEAN_MARKER = struct.pack("<HHI", 0x1985, 0x2003, 8)
CLEAN_OOB_BYTES = (2, 3, 4, 14, 15, 18, 19, 20)


def read_boot_images(data):
    headers, offset = read_header(data)
    releases = [value for tag, value in headers if tag == 0x31]
    if len(releases) != 1 or releases[0] not in RELEASES:
        raise ValueError("expected a Nokia N800 or N810 Diablo combined update")
    release = releases[0]
    device, product, hardware = RELEASES[release]
    images = {}
    components = []
    seen_types = set()
    layout = None
    versions = {}
    for kind, payload, metadata in read_images(data, offset):
        if kind in OS_IMAGE_TYPES and kind not in seen_types:
            images[kind] = payload
            records = [value for tag, value in metadata if tag == 0x31]
            if len(records) != 1:
                raise ValueError(f"expected one version record for {kind.decode()}")
            versions[kind.decode()] = records[0].rstrip(b"\0").decode("ascii")
            if kind == b"kernel":
                records = [value for tag, value in metadata if tag == 0x2f]
                if len(records) != 1:
                    raise ValueError("expected one flash layout record in the kernel header")
                layout = records[0]
        elif kind not in BOOT_IMAGE_TYPES:
            raise ValueError(f"unexpected or duplicate FIASCO component {kind!r}")
        # Multiple bootloader variants remain in the manifest. Direct boot skips them.
        seen_types.add(kind)
        components.append({"type": kind.decode(), "size": len(payload), "sha256": sha256(payload).hexdigest()})
    if seen_types != OS_IMAGE_TYPES | BOOT_IMAGE_TYPES:
        raise ValueError("missing FIASCO components")
    validate_payloads(images)
    return (device, product, hardware), release.rstrip(b"\0").decode(), images, components, versions, layout


def partitions_from_layout(layout):
    # Diablo's FIASCO layout follows the fixed NOLO bootloader and CAL allocations.
    # The records identify kernel, initfs and the remainder of the chip for rootfs.
    if len(layout) != 33 or layout[0] != 1 or layout[14] != 3:
        raise ValueError("unsupported Diablo flash layout header")
    kernel, initfs, rootfs = tuple(struct.iter_unpack(">BBI", layout[15:]))
    if (kernel[:2], initfs[:2], rootfs) != ((3, 2), (4, 2), (5, 1, 0)):
        raise ValueError("unsupported Diablo flash partition records")
    sizes = (("bootloader", BLOCK_DATA, 0x400), ("config", 3 * BLOCK_DATA, 0),
             ("kernel", kernel[2], 0), ("initfs", initfs[2], 0))
    offset = 0
    partitions = []
    for name, size, mask in sizes:
        if not size or size % BLOCK_DATA or offset + size >= FLASH_DATA:
            raise ValueError(f"invalid {name} partition size")
        partitions.append({"name": name, "offset": offset, "size": size, "mask": mask})
        offset += size
    return partitions + [{"name": "rootfs", "offset": offset, "size": FLASH_DATA - offset, "mask": 0}]


def write_onenand(output, partitions, regions):
    digest = sha256()
    clean_block = bytearray(ERASED_BLOCK)
    for position, byte in zip(CLEAN_OOB_BYTES, CLEAN_MARKER):
        clean_block[PAGE_DATA + position] = byte
    for part in partitions:
        name = part["name"]
        contents = regions.get(name, b"")
        if len(contents) > part["size"]:
            raise ValueError(f"{name} firmware exceeds its OneNAND partition")
        for offset in range(0, part["size"], BLOCK_DATA):
            block = contents[offset:offset + BLOCK_DATA]
            filesystem = name in ("initfs", "rootfs")
            if not block:
                raw = clean_block if filesystem else ERASED_BLOCK
            else:
                block = bytes(block).ljust(BLOCK_DATA, b"\xff")
                raw = bytearray(clean_block if filesystem and block == ERASED_DATA else ERASED_BLOCK)
                for page in range(PAGES_PER_BLOCK):
                    start = page * PAGE_DATA
                    raw_start = page * (PAGE_DATA + PAGE_SPARE)
                    raw[raw_start:raw_start + PAGE_DATA] = block[start:start + PAGE_DATA]
            output.write(raw)
            digest.update(raw)
    return digest.hexdigest()


def bme_calibration(product):
    # Diablo accepts the legacy PMM calibration group. Use the stock default
    # coefficients for the virtual battery and charger.
    pmm = bytearray(0x600)
    signature = b"BME-PMM-BLOCK01"
    pmm[:len(signature)] = signature
    pmm[0x10] = 1 << 2
    offset, battery_id_pullup, thermistor_pullup = BME_ADC_DEFAULTS[product]
    struct.pack_into(">hh", pmm, 0x400, offset, 13189)
    struct.pack_into(">h", pmm, 0x420, battery_id_pullup)
    struct.pack_into(">hhh", pmm, 0x430, thermistor_pullup, 4050, 298)
    return bytes(pmm)


def import_firmware(source, destination):
    if destination.exists() or destination.is_symlink():
        raise FileExistsError(f"machine folder already exists: {destination}")
    with source.open("rb") as stream:
        data = memoryview(stream.read(FLASH_DATA + 1))
    if len(data) > FLASH_DATA:
        raise ValueError("FIASCO update is larger than the OneNAND data area")
    (device, product, hardware), release, images, components, versions, layout = read_boot_images(data)
    partitions = partitions_from_layout(layout)

    # CAL occupies two identical system blocks and one user block. These records
    # describe an emulated board. The optional write-once area starts erased.
    system = cal_record(b"product", product.encode() + b"\0")
    system += cal_record(b"bme", bme_calibration(product))
    # Diablo's bt-cal reads six address bytes after the four-byte record prefix.
    bluetooth = bytes((2, 0, 0, 8, 0, 0x34 if product == "RX-34" else 0x44))
    system += cal_record(b"bt-id", bytes(4) + bluetooth)
    system = system.ljust(BLOCK_DATA, b"\xff")
    settings = cal_record(b"hw-ver", hardware.encode(), user=True)
    rd_flags = b"master,no-omap-wd,no-retu-wd,no-lifeguard-reset,serial-console"
    settings += cal_record(b"r&d_mode", rd_flags + b"\0", user=True)
    regions = {
        "config": system + system + settings,
        "kernel": images[b"kernel"],
        "initfs": images[b"initfs"],
        "rootfs": images[b"rootfs"],
    }
    with TemporaryDirectory(dir=destination.parent, prefix=".nokia-n8x0-") as directory:
        folder = Path(directory)
        (folder / "kernel.zImage").write_bytes(images[b"kernel"])
        (folder / "initfs.jffs2").write_bytes(images[b"initfs"])
        with (folder / "onenand.bin").open("wb") as output:
            flash_hash = write_onenand(output, partitions, regions)
        (folder / "onenand-otp.bin").write_bytes(ERASED_BLOCK)
        lines = [f"{p['name']} 0x{p['offset']:x} 0x{p['size']:x} 0x{p['mask']:x}\n" for p in partitions]
        (folder / "partitions.txt").write_text("".join(lines), encoding="ascii")
        manifest = {
            "device": device,
            "product": product,
            "hardware_revision": hardware,
            "synthetic_cal": {"r&d_mode": rd_flags.decode(), "otp_erased": True, "bme": "diablo-defaults"},
            "release": release,
            "component_versions": versions,
            "fiasco_sha256": sha256(data).hexdigest(),
            "components": components,
            "onenand_sha256": flash_hash,
            "onenand_otp_sha256": sha256(ERASED_BLOCK).hexdigest(),
            "geometry": {
                "data_bytes": FLASH_DATA, "page_data_bytes": PAGE_DATA, "page_spare_bytes": PAGE_SPARE,
                "pages_per_block": PAGES_PER_BLOCK,
            },
            "partitions": partitions,
        }
        (folder / "firmware.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        for path in folder.iterdir():
            path.chmod(0o600)
        folder.rename(destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("firmware", type=Path, help="N800 or N810 Diablo combined FIASCO image")
    parser.add_argument("machine_folder", type=Path, help="new directory for the direct-boot files")
    args = parser.parse_args()
    try:
        import_firmware(args.firmware, args.machine_folder)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    main()
