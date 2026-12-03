#!/usr/bin/env python3
"""Assemble Treo 650 boot pages, BinFS and initial NVFS from an imported updater."""

import argparse
from pathlib import Path
import os
import runpy
import shutil
import struct
from zipfile import BadZipFile

PAGE = 512
ROW = 528
ROWS = 131072
BLOCK_PAIR = 128
PARTITION_LBA = 1
SPL_FIRST_PAIR = 5
MEDIA_HEADER_PAIR = 13
VOLUME_FIRST_PAIR = 16
SECTORS_PER_RELIABLE_PAIR = 64
VOLUME_SPARES = 16


def write_row(image, row, data, spare=b""):
    if len(data) != PAGE or len(spare) > ROW - PAGE or not 0 <= row < ROWS:
        raise ValueError("invalid flash row")
    position = row * ROW
    image[position:position + PAGE] = data
    image[position + PAGE:position + PAGE + len(spare)] = spare


def write_reliable(image, row, data, spare=b""):
    for copy in (row, row + 1):
        write_row(image, copy, data, spare)


def put_zip(disk, lba, data):
    offset = lba * PAGE
    struct.pack_into("<I", disk, offset, len(data))
    offset += PAGE
    disk[offset:offset + len(data)] = data
    return lba + 1 + (len(data) + PAGE - 1) // PAGE


def make_disk(pieces):
    palm_loader = pieces["ace-palmos-tpl.zip"]
    htc_loader = pieces["ace-htc-tpl.zip"]
    palm_os = pieces["ace-palmos.zip"]
    disk = bytearray(128 * PAGE + len(palm_loader) + len(htc_loader) + len(palm_os))
    disk[450] = 0x21
    struct.pack_into("<I", disk, 454, PARTITION_LBA)
    disk[510:512] = b"\x55\xaa"
    table = (PARTITION_LBA + 8) * PAGE
    struct.pack_into("<IIH", disk, table, 0xACECAFE0, 4, 2)
    lba = PARTITION_LBA + 9
    for slot, (address, payload) in enumerate(((0xA1740000, palm_loader),
                                                (0xA0000000, htc_loader),
                                                (0xA0000000, palm_os))):
        struct.pack_into("<II", disk, table + 16 + 16 * slot, address, lba - PARTITION_LBA)
        lba = put_zip(disk, lba, payload)
    struct.pack_into("<I", disk, 458, lba - PARTITION_LBA)
    return disk[:lba * PAGE]


def reliable_row(pair, sector):
    # Consecutive sectors alternate planes. Each physical page has a reliable copy.
    return pair * BLOCK_PAIR + (sector & 1) * (BLOCK_PAIR // 2) + (sector & ~1)


def make_nvfs_disk(sectors):
    disk = bytearray(sectors * PAGE)
    partition_sectors = sectors - PARTITION_LBA
    disk[450] = 0x06
    struct.pack_into("<II", disk, 454, PARTITION_LBA, partition_sectors)
    disk[510:512] = b"\x55\xaa"

    cluster_sectors = 4
    fat_sectors = (partition_sectors // cluster_sectors + 255) // 256
    root_entries = 512
    boot = PARTITION_LBA * PAGE
    disk[boot:boot + 11] = b"\xeb\x3c\x90MSDOS5.0"
    struct.pack_into("<HBHBHHBHHHII", disk, boot + 11,
                     PAGE, cluster_sectors, 1, 2, root_entries, partition_sectors,
                     0xf8, fat_sectors, 32, 64, PARTITION_LBA, 0)
    struct.pack_into("<BBBI", disk, boot + 36, 0x80, 0, 0x29, 1)
    disk[boot + 43:boot + 62] = b"BUILTIN    FAT16   "
    disk[boot + 510:boot + 512] = b"\x55\xaa"
    for start in (boot + PAGE, boot + (1 + fat_sectors) * PAGE):
        struct.pack_into("<HH", disk, start, 0xfff8, 0xffff)

    # Palm OS detects first use from the empty directory and creates PALM_DM.
    return disk


def write_volume(image, start, units, disk):
    # Each logical unit occupies one block pair, followed by the writable spare units.
    disk = disk.ljust(units * SECTORS_PER_RELIABLE_PAIR * PAGE, b"\0")
    for sector in range(units * SECTORS_PER_RELIABLE_PAIR):
        unit, offset = divmod(sector, SECTORS_PER_RELIABLE_PAIR)
        if offset == 0:
            spare = struct.pack("<HHHBB", 0xb800, unit, 0xffff, 0x70, 0xff)
        else:
            spare = struct.pack("<HHHH", 0xb800 + offset, 0xc000 + offset - 1, 0xffff, 0xffff)
        row = reliable_row(start + unit, offset)
        write_reliable(image, row, disk[sector * PAGE:(sector + 1) * PAGE], spare)


def make_flash(directory):
    names = ("ace-spl", "ace-palmos-tpl.zip", "ace-htc-tpl.zip", "ace-palmos.zip")
    return flash_from_pieces({name: (directory / name).read_bytes() for name in names})


def flash_from_pieces(pieces):
    spl = pieces["ace-spl"]
    if len(spl) != 256 * 2 * PAGE:
        raise ValueError("invalid paired SPL size")
    image = bytearray(b"\xff") * (ROWS * ROW)
    for page in range(256):
        # The IPL skips plane 1 and looks for the BIPO marker on each next block pair.
        group, index = divmod(page, 32)
        row = (group + SPL_FIRST_PAIR) * BLOCK_PAIR + 2 * index
        start = page * 2 * PAGE
        if spl[start:start + PAGE] != spl[start + PAGE:start + 2 * PAGE]:
            raise ValueError("SPL copies differ")
        write_reliable(image, row, spl[start:start + PAGE], b"BIPO" if not index else b"")
    binfs = make_disk(pieces)
    unit_size = SECTORS_PER_RELIABLE_PAIR * PAGE
    binfs_units = (len(binfs) + unit_size - 1) // unit_size
    nvfs_start = VOLUME_FIRST_PAIR + binfs_units + VOLUME_SPARES
    nvfs_units = ROWS // BLOCK_PAIR - nvfs_start - VOLUME_SPARES
    if nvfs_units < 260:
        raise ValueError("updater leaves too little room for a FAT16 NVFS volume")

    header = bytearray(PAGE)
    header[:6] = b"CNAND\0"
    struct.pack_into("<IIIIII", header, 0x0c, 0, 2, 0, 0, 0, 100)
    struct.pack_into("<I4s4s4s", header, 0x24, 2, b"\0" * 4, b"6100", b"CORE")
    header[0x34:0x38] = b"6100"
    for i, (start, units) in enumerate(((VOLUME_FIRST_PAIR, binfs_units), (nvfs_start, nvfs_units))):
        total = units + VOLUME_SPARES
        # Counts, physical bounds, type flags and logical volume identifier.
        struct.pack_into("<10I", header, 0x3c + i * 0x38,
                         total, units, 0, 0, VOLUME_SPARES, start, start + total - 1,
                         start, 0x0c200000, 0xff)
    for sector in (0, 4):
        write_reliable(image, reliable_row(MEDIA_HEADER_PAIR, sector), header, b"\0" * 8)
    # The factory bad-block bitmap marks every block on this floor as healthy.
    for row in (4, 0x44):
        write_reliable(image, row, b"\xff" * PAGE, b"\xff" * 7 + b"\0")

    write_volume(image, VOLUME_FIRST_PAIR, binfs_units, binfs)
    write_volume(image, nvfs_start, nvfs_units, make_nvfs_disk(nvfs_units * SECTORS_PER_RELIABLE_PAIR))
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--updater", action="store_true",
                        help="read a Palm updater EXE or ZIP and write IPL and flash into a new directory")
    parser.add_argument("input", type=Path, help="imported boot pieces, or a Palm updater with --updater")
    parser.add_argument("output", type=Path, help="new raw flash file, or new private directory with --updater")
    args = parser.parse_args()
    try:
        if args.updater:
            import_updater = runpy.run_path(str(Path(__file__).with_name("treo650-import.py")))["import_updater"]
            pieces = import_updater(args.input)
            image = flash_from_pieces(pieces)
            args.output.mkdir(mode=0o700)
            try:
                write_file(args.output / "ace-ipl", pieces["ace-ipl"])
                write_file(args.output / "flash.bin", image)
            except OSError:
                shutil.rmtree(args.output)
                raise
        else:
            write_file(args.output, make_flash(args.input))
    except (OSError, ValueError, BadZipFile, NotImplementedError, RuntimeError) as error:
        parser.exit(1, f"treo650-make-flash: {error}\n")


def write_file(path, data):
    with os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as output:
        output.write(data)


if __name__ == "__main__":
    main()
