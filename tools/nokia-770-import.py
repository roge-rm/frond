#!/usr/bin/env python3
"""Prepare a Nokia 770 Maemo 2.2 machine folder from its FIASCO update."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from nokia_fiasco import cal_record, read_header, read_images, validate_payloads


PAGE_DATA = 2048
PAGE_OOB = 64
PAGES_PER_BLOCK = 64
BLOCK_DATA = PAGE_DATA * PAGES_PER_BLOCK
NAND_DATA = 128 * 1024 * 1024
ECC_STEP = 512
ECC_OFFSET = 40
ERASED_PAGE = b"\xff" * PAGE_DATA
ERASED_OOB = b"\xff" * PAGE_OOB
ERASED_BLOCK = (ERASED_PAGE + ERASED_OOB) * PAGES_PER_BLOCK
BYTE_PARITY = tuple(value.bit_count() & 1 for value in range(256))
BIT_MASKS = (0xaa, 0xcc, 0xf0)

# The unshifted five-partition layout used by the 770's NOLO.
PARTITIONS = (
    ("bootloader", 0, 0x020000, True),
    ("config", 0x020000, 0x080000, False),
    ("kernel", 0x080000, 0x280000, True),
    ("initfs", 0x280000, 0x480000, False),
    ("root", 0x480000, NAND_DATA, False),
)
RELEASE = b"SU-18_2006SE_3.2006.49-2_PR_MR0"
IMAGE_TYPES = (b"kernel", b"initfs", b"rootfs", b"2nd", b"xloader", b"secondary")


def fiasco_images(data):
    headers, offset = read_header(data)
    if (0x31, RELEASE + b"\0") not in headers:
        raise ValueError("expected the Nokia 770 Maemo 2.2 combined update")
    images = {}
    for kind, payload, _ in read_images(data, offset):
        if kind not in IMAGE_TYPES or kind in images:
            raise ValueError(f"unexpected or duplicate FIASCO component {kind!r}")
        images[kind] = payload
    if images.keys() != set(IMAGE_TYPES):
        raise ValueError("missing FIASCO components")
    return images


def ecc(step):
    column = 0
    odd_rows = 0
    for position, value in enumerate(step):
        column ^= value
        if BYTE_PARITY[value]:
            odd_rows ^= position
    odd_columns = sum(BYTE_PARITY[column & mask] << bit for bit, mask in enumerate(BIT_MASKS))
    odd = (odd_rows << 3) | odd_columns
    even = odd ^ (0xfff if BYTE_PARITY[column] else 0)
    # OMAP1710 stores the even and odd parity groups in register order.
    return bytes((even & 0xff, odd & 0xff, (even >> 8) | ((odd >> 8) << 4)))


def write_nand(output, regions):
    for name, base, end, _ in PARTITIONS:
        contents = regions.get(name, b"")
        if len(contents) > end - base:
            raise ValueError(f"{name} firmware exceeds its NAND partition")
        for offset in range(0, end - base, BLOCK_DATA):
            block = contents[offset:offset + BLOCK_DATA]
            if not block:
                output.write(ERASED_BLOCK)
                continue
            block = bytes(block).ljust(BLOCK_DATA, b"\xff")
            raw = bytearray()
            for page in range(0, BLOCK_DATA, PAGE_DATA):
                data = block[page:page + PAGE_DATA]
                raw.extend(data)
                if data == ERASED_PAGE:
                    raw.extend(ERASED_OOB)
                    continue
                oob = bytearray(ERASED_OOB)
                for start in range(0, PAGE_DATA, ECC_STEP):
                    position = ECC_OFFSET + (start // ECC_STEP) * 3
                    oob[position:position + 3] = ecc(data[start:start + ECC_STEP])
                raw.extend(oob)
            output.write(raw)


def import_firmware(source, destination):
    if destination.exists() or destination.is_symlink():
        raise FileExistsError(f"machine folder already exists: {destination}")
    with source.open("rb") as stream:
        data = memoryview(stream.read(NAND_DATA + 1))
    if len(data) > NAND_DATA:
        raise ValueError("FIASCO update is larger than the 770 NAND")
    images = fiasco_images(data)
    validate_payloads(images)

    # CAL has two one-block system copies followed by the user block.
    product = cal_record(b"product", b"SU-18\0").ljust(BLOCK_DATA, b"\xff")
    settings = cal_record(b"hw-ver", b"0000", user=True)
    settings += cal_record(b"r&d_mode",
                           b"master,no-omap-wd,no-retu-wd,no-lifeguard-reset,serial-console\0",
                           user=True)
    regions = {
        "config": product + product + settings,
        "kernel": images[b"kernel"],
        "initfs": images[b"initfs"],
        "root": images[b"rootfs"],
    }
    with TemporaryDirectory(dir=destination.parent, prefix=".nokia-770-") as directory:
        folder = Path(directory)
        (folder / "kernel.zImage").write_bytes(images[b"kernel"])
        with (folder / "nand.bin").open("wb") as output:
            write_nand(output, regions)
        with (folder / "nand.bin").open("rb") as output:
            nand_hash = sha256()
            for block in iter(lambda: output.read(len(ERASED_BLOCK)), b""):
                nand_hash.update(block)
        parts = [
            f"{(end - start) // 1024}k({name}){'ro' if readonly else ''}"
            if end != NAND_DATA else f"-({name})"
            for name, start, end, readonly in PARTITIONS
        ]
        manifest = {
            "device": "nokia-770",
            "fiasco_sha256": sha256(data).hexdigest(),
            "components_sha256": {name.decode(): sha256(part).hexdigest() for name, part in images.items()},
            "nand_sha256": nand_hash.hexdigest(),
            "mtdparts": "omap-nand:" + ",".join(parts),
        }
        (folder / "firmware.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        for path in folder.iterdir():
            path.chmod(0o600)
        folder.rename(destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("firmware", type=Path, help="Nokia 770 Maemo 2.2 combined FIASCO image")
    parser.add_argument("machine_folder", type=Path, help="new directory for the direct-boot files")
    args = parser.parse_args()
    try:
        import_firmware(args.firmware, args.machine_folder)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    main()
