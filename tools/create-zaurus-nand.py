#!/usr/bin/env python3
"""Build a raw Zaurus NAND image from an extracted Sharp card updater."""

import argparse
from dataclasses import dataclass
import os
from pathlib import Path
import struct
import sys
import tempfile
import zlib


PAGE_DATA = 2048
PAGE_SPARE = 64
PAGES_PER_BLOCK = 64
BLOCK_BYTES = PAGE_DATA * PAGES_PER_BLOCK
TOTAL_BLOCKS = 1024
LOGICAL_BYTES = 0x680000
BOOT_BYTES = 0x700000
KERNEL_OFFSET = 0xE0000
KERNEL_CAPACITY = 0x13C000
ERASED_STEP = b"\xff" * 256
# The Sharp driver scatters two ECC triples across each 16-byte spare quarter.
ECC_OFFSETS = (5, 1, 2, 3, 6, 7)
ROW_PARITY = tuple(sum(1 << (2 * bit + ((position >> bit) & 1))
                       for bit in range(8)) for position in range(256))
BYTE_PARITY = tuple(byte.bit_count() & 1 for byte in range(256))
COLUMN_PARITY = tuple(sum(((columns & mask).bit_count() & 1) << bit
                          for bit, mask in enumerate((0x55, 0xAA, 0x33, 0xCC, 0x0F, 0xF0)))
                      for columns in range(256))


@dataclass(frozen=True)
class UpdaterLayout:
    model: str
    machine: bytes
    version: bytes
    locale: int
    hardware_number: int
    page_data: int
    page_spare: int
    pages_per_block: int
    total_blocks: int
    logical_bytes: int
    home_offset: int
    root_capacity: int

    @property
    def block_bytes(self):
        return self.page_data * self.pages_per_block


C3100 = UpdaterLayout("SL-C3100", b"SHARP Borzoi", b"1.02" + bytes(4),
                      2, 8, PAGE_DATA, PAGE_SPARE, PAGES_PER_BLOCK, TOTAL_BLOCKS,
                      LOGICAL_BYTES, 0x2700000, 0x2000000)
B500 = UpdaterLayout("SL-B500", b"SHARP Poodle", b"1.50" + bytes(4),
                     2, 4, 512, 16, 32, 4096, 0x6a0000, 0x2500000, 0x1680000)
SL5600 = UpdaterLayout("SL-5600", b"SHARP Poodle", b"1.32 E\r\0",
                       0, 4, 512, 16, 32, 4096, 0x6a0000, 0x2500000, 0x1680000)
LAYOUTS = {layout.model: layout for layout in (C3100, B500, SL5600)}


def read_bounded(path, maximum):
    with path.open("rb") as source:
        data = source.read(maximum + 1)
    if len(data) > maximum:
        raise ValueError(f"{path.name} is bigger than its NAND area")
    return data


def checksum(data):
    return sum(data) & 0xffff


def valid_version_record(record, payload, layout):
    return (record[:14] == b"SHARP!" + layout.version and
            int.from_bytes(record[14:16], "little") == checksum(payload))


def validate_kernel(kernel, layout):
    if len(kernel) != KERNEL_CAPACITY or not valid_version_record(kernel[-16:], kernel[:-16], layout):
        raise ValueError("invalid zImage.bin version, size or checksum")
    magic, start, end = struct.unpack_from("<III", kernel, 0x24)
    length = end - start
    if magic != 0x016F2818 or not 48 < length <= len(kernel) - 16:
        raise ValueError("invalid ARM zImage header")
    gzip_offset = kernel.find(b"\x1f\x8b\x08", 48, length)
    if gzip_offset < 0:
        raise ValueError(f"missing compressed {layout.model} kernel")
    decoder = zlib.decompressobj(16 + zlib.MAX_WBITS)
    decoded = decoder.decompress(kernel[gzip_offset:length], 8 * 1024 * 1024)
    if not decoder.eof or layout.machine + b"\0" not in decoded:
        raise ValueError(f"zImage.bin does not contain a complete {layout.model} kernel")


def validate_root(initrd, layout):
    root = initrd[16:]
    if (not 12 <= len(root) <= layout.root_capacity or len(root) % layout.page_data or
            not valid_version_record(initrd[:16], root, layout)):
        raise ValueError("invalid initrd.bin version, size or checksum")
    magic, _, length, crc = struct.unpack_from("<HHII", root)
    if magic != 0x1985 or not 12 <= length <= len(root) or crc != jffs2_crc(root[:8]):
        raise ValueError("initrd.bin does not start with a JFFS2 node")
    return root


def jffs2_crc(data):
    return zlib.crc32(data, 0xffffffff) ^ 0xffffffff


def validate_master(master, kernel_record, root_record, layout):
    if (len(master) != 0x4000 or master[:16] != b"SHARP MASTER VER" or
            master[0x16:0x1a] != layout.version[:4] or
            struct.unpack_from("<H", master, 0xffe)[0] != checksum(master[:0xffe]) or
            master[0x80:0x90] != kernel_record or master[0x90:0xa0] != root_record):
        raise ValueError(f"mversion.bin does not match the {layout.model} kernel and root")


def boot_area(kernel, master, layout):
    boot = bytearray(b"\xff" * layout.logical_bytes)
    table = b"".join(struct.pack("<II4sI", start, end, tag, 0) for start, end, tag in (
        (0, BOOT_BYTES, b"BOOT"),
        (BOOT_BYTES, layout.home_offset, b"FSRO"),
        (layout.home_offset, layout.total_blocks * layout.block_bytes, b"FSRW"),
    ))
    for address in (0x60000, 0x64000):
        boot[address:address + len(table)] = table
    params = bytearray(0x80)
    params[:16] = b"SHARP SL-series "
    # writerominfo reads the locale at 0x10 and the audio hardware index at 0x16.
    struct.pack_into("<H4xH", params, 0x10, layout.locale, layout.hardware_number)
    model = layout.model.encode("ascii") + b"\0"
    params[0x30:0x30 + len(model)] = model
    boot[0x68000:0x68000 + len(params)] = params
    boot[0x70000:0x70000 + len(master)] = master
    boot[KERNEL_OFFSET:KERNEL_OFFSET + len(kernel)] = kernel
    return boot


MAINTENANCE_KERNEL = 0x220000
MAINTENANCE_INITRD = 0x360000
VERSION_BLOCK = 0x48000
VERSION_ENTRY = 0x30
# Version-block part IDs: MAINTE.BIN, the maintenance ZIMAGE.BIN and INITRD.GZ.
MAINTENANCE_IDS = (1, 3, 4)
DBK_HEADER = 16
DBK_RECORD = DBK_HEADER + BLOCK_BYTES + PAGE_SPARE * PAGES_PER_BLOCK


def dbk_logical(dbk):
    """Map the boot area of an SL-C3100 service backup (DBK) by its FTL tags."""
    if (len(dbk) != DBK_HEADER + TOTAL_BLOCKS * DBK_RECORD or dbk[:12] != b"[I]JFFS2TOP:" or
            struct.unpack_from("<I", dbk, 12)[0] != LOGICAL_BYTES):
        raise ValueError("the DBK is not an SL-C3100 NAND backup")
    blocks = {}
    for physical in range(BOOT_BYTES // BLOCK_BYTES):
        record = DBK_HEADER + physical * DBK_RECORD
        main = record + DBK_HEADER
        spare = dbk[main + BLOCK_BYTES:main + BLOCK_BYTES + 2 * PAGE_SPARE]
        if spare[0] != 0xff or spare[PAGE_SPARE] != 0xff:
            continue
        tag, second, third = struct.unpack_from("<HHH", spare, 8)
        if tag != second and tag != third:
            if second != third:
                continue
            tag = second
        logical = (tag >> 1) & 0x3ff
        if logical >= LOGICAL_BYTES // BLOCK_BYTES or tag.bit_count() & 1:
            continue
        if logical in blocks:
            raise ValueError("the DBK has two copies of a boot block")
        blocks[logical] = dbk[main:main + BLOCK_BYTES]
    return bytes(b"".join(blocks.get(logical, b"\xff" * BLOCK_BYTES)
                          for logical in range(LOGICAL_BYTES // BLOCK_BYTES)))


def add_maintenance(boot, dbk):
    """Copy MAINTE.BIN, the maintenance zImage and INITRD.GZ with their version entries from a DBK."""
    source = dbk_logical(dbk)
    if source[0x68000:0x68010] != b"SHARP SL-series " or source[0x68030:0x68039] != b"SL-C3100\0":
        raise ValueError("the DBK is not from an SL-C3100")
    if (source[3] != 0xea or
            struct.unpack_from("<I", source, MAINTENANCE_KERNEL + 0x24)[0] != 0x016F2818 or
            source[MAINTENANCE_INITRD:MAINTENANCE_INITRD + 2] != b"\x1f\x8b"):
        raise ValueError("the DBK has no update mode")
    boot[:0x40000] = source[:0x40000]
    boot[MAINTENANCE_KERNEL:] = source[MAINTENANCE_KERNEL:]
    for part in MAINTENANCE_IDS:
        entry = VERSION_BLOCK + (part - 1) * VERSION_ENTRY
        if (source[entry:entry + 4] == b"\x55\xaa\x55\xaa" and
                struct.unpack_from("<I", source, entry + 16)[0] == part):
            boot[entry:entry + VERSION_ENTRY] = source[entry:entry + VERSION_ENTRY]


def ecc(data):
    if data == ERASED_STEP:
        return b"\xff\xff\xff"
    lines = columns = 0
    for value, row in zip(data, ROW_PARITY):
        columns ^= value
        if BYTE_PARITY[value]:
            lines ^= row
    return bytes(((lines >> 8) ^ 255, (lines & 255) ^ 255, (COLUMN_PARITY[columns] << 2) ^ 255))


def write_block(stream, data, layout, logical=None):
    page_bytes = layout.page_data + layout.page_spare
    offsets = ECC_OFFSETS if layout.page_data > 512 else (0, 1, 2, 3, 6, 7)
    raw = bytearray(page_bytes * layout.pages_per_block)
    for page in range(layout.pages_per_block):
        data_offset = page * layout.page_data
        main = data[data_offset:data_offset + layout.page_data]
        raw_offset = page * page_bytes
        raw[raw_offset:raw_offset + layout.page_data] = main
        spare = bytearray(b"\xff" * layout.page_spare)
        for quarter in range(layout.page_data // 512):
            row = quarter * 512
            codes = ecc(main[row:row + 256]) + ecc(main[row + 256:row + 512])
            for offset, value in zip(offsets, codes):
                spare[quarter * 16 + offset] = value
        if page == 0 and logical is not None:
            tag = 0x1000 | (logical << 1)
            spare[8:14] = struct.pack("<H", tag | (tag.bit_count() & 1)) * 3
        raw[raw_offset + layout.page_data:raw_offset + page_bytes] = spare
    stream.write(raw)


def write_image(stream, boot, root, layout):
    block_bytes = layout.block_bytes
    erased_block = b"\xff" * (layout.pages_per_block * (layout.page_data + layout.page_spare))
    logical_blocks = layout.logical_bytes // block_bytes
    boot_blocks = BOOT_BYTES // block_bytes
    for logical in range(logical_blocks):
        start = logical * block_bytes
        write_block(stream, boot[start:start + block_bytes], layout, logical)
    for _ in range(boot_blocks - logical_blocks):
        stream.write(erased_block)
    for start in range(0, len(root), block_bytes):
        write_block(stream, root[start:start + block_bytes].ljust(block_bytes, b"\xff"), layout)
    root_blocks = (len(root) + block_bytes - 1) // block_bytes
    for _ in range(layout.total_blocks - boot_blocks - root_blocks):
        stream.write(erased_block)


def create_image(updater, output, maintenance_dbk=None, layout=C3100):
    if maintenance_dbk is not None and layout != C3100:
        raise ValueError("the maintenance DBK option is only available for SL-C3100")
    kernel = read_bounded(updater / "zImage.bin", KERNEL_CAPACITY)
    initrd = read_bounded(updater / "initrd.bin", layout.root_capacity + 16)
    master = read_bounded(updater / "mversion.bin", 0x4000)
    validate_kernel(kernel, layout)
    root = validate_root(initrd, layout)
    validate_master(master, kernel[-16:], initrd[:16], layout)
    boot = boot_area(kernel, master, layout)
    if maintenance_dbk is not None:
        add_maintenance(boot, maintenance_dbk.read_bytes())

    with tempfile.TemporaryDirectory(prefix=".frond-zaurus-nand-", dir=output.parent) as scratch:
        image = Path(scratch) / "nand.bin"
        fd = os.open(image, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "wb") as stream:
            write_image(stream, boot, root, layout)
            stream.flush()
            os.fsync(stream.fileno())
        os.link(image, output)


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
        epilog="Extract the updater as an archive first. For an SL-C3100, use the matching hdimage1.tgz "
               "for the Microdrive and start the new NAND with a factory boot to initialise /home.",
    )
    parser.add_argument("--model", choices=LAYOUTS, default=C3100.model)
    parser.add_argument("--updater-dir", type=Path, required=True,
                        help="directory containing zImage.bin, initrd.bin and mversion.bin")
    parser.add_argument("--output", type=Path, required=True, help="new raw NAND image with spare bytes")
    parser.add_argument("--maintenance-dbk", type=Path,
                        help="SL-C3100 DBK to copy Sharp's update mode (MAINTE.BIN, the maintenance "
                             "zImage and INITRD.GZ) from; the updater has none")
    args = parser.parse_args()
    try:
        create_image(args.updater_dir, args.output, args.maintenance_dbk, LAYOUTS[args.model])
    except (OSError, ValueError, zlib.error) as error:
        print(f"Could not create Zaurus NAND image: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
