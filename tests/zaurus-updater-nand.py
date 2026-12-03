#!/usr/bin/env python3
"""Check the Sharp updater NAND builder with synthetic input files."""

import gzip
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib


ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools/create-zaurus-nand.py"
PAGE = 2048
RAW_PAGE = PAGE + 64
BLOCK = PAGE * 64
RAW_BLOCK = RAW_PAGE * 64


def record(payload):
    return b"SHARP!1.02" + bytes(4) + struct.pack("<H", sum(payload) & 0xffff)


def write_master(path, data):
    struct.pack_into("<H", data, 0xffe, sum(data[:0xffe]) & 0xffff)
    path.write_bytes(data)


def synthetic_dbk(model=b"SL-C3100\0", maintenance=True):
    """An SL-C3100 service backup with the update-mode parts, boot blocks in reverse order."""
    spare_run = 64 * 64
    record_bytes = 16 + BLOCK + spare_run
    dbk = bytearray(b"\xff" * (16 + 1024 * record_bytes))
    dbk[:16] = b"[I]JFFS2TOP:" + struct.pack("<I", 0x680000)
    boot = bytearray(b"\xff" * 0x680000)
    if maintenance:
        boot[:0x40000] = bytes((index * 13 + 1) & 0xff for index in range(0x40000))
        boot[3] = 0xea
        boot[0x220000:] = bytes((index * 7 + 5) & 0xff for index in range(0x680000 - 0x220000))
        struct.pack_into("<I", boot, 0x220024, 0x016f2818)
        boot[0x360000:0x360002] = b"\x1f\x8b"
    for part in range(1, 9):
        entry = 0x48000 + (part - 1) * 0x30
        boot[entry:entry + 0x30] = (b"\x55\xaa\x55\xaa" + b"PART%d" % part + bytes(7) +
                                    struct.pack("<I", part) + bytes(28))
    boot[0x41000:0x41005] = b"DONOR"
    boot[0x68000:0x68010] = b"SHARP SL-series "
    boot[0x68030:0x68039] = model
    for physical in range(1024):
        record = 16 + physical * record_bytes
        dbk[record:record + 8] = struct.pack("<I", physical * BLOCK) + b"[GP]"
    for logical in range(0x680000 // BLOCK):
        physical = 55 - logical
        record = 16 + physical * record_bytes
        dbk[record + 4:record + 8] = b"[GL]"
        dbk[record + 16:record + 16 + BLOCK] = boot[logical * BLOCK:(logical + 1) * BLOCK]
        tag = 0x1000 | (logical << 1)
        tag |= tag.bit_count() & 1
        spare = record + 16 + BLOCK
        dbk[spare + 8:spare + 14] = struct.pack("<H", tag) * 3
    return dbk, boot


class UpdaterNandTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.inputs = Path(directory.name)
        self.output = self.inputs / "nand.bin"

        kernel = bytearray(b"\xff" * (0x13c000 - 16))
        payload = gzip.compress(b"Linux version synthetic\0SHARP Borzoi\0", mtime=0)
        struct.pack_into("<III", kernel, 0x24, 0x016f2818, 0, 48 + len(payload))
        kernel[48:48 + len(payload)] = payload
        self.kernel = kernel + record(kernel)
        (self.inputs / "zImage.bin").write_bytes(self.kernel)

        root = bytearray(b"\xff" * PAGE)
        struct.pack_into("<HHI", root, 0, 0x1985, 0x2003, 12)
        struct.pack_into("<I", root, 8, zlib.crc32(root[:8], 0xffffffff) ^ 0xffffffff)
        self.initrd = record(root) + root
        (self.inputs / "initrd.bin").write_bytes(self.initrd)

        self.master = bytearray(b"\xff" * 0x4000)
        self.master[:16] = b"SHARP MASTER VER"
        self.master[0x16:0x1a] = b"1.02"
        self.master[0x80:0x90] = record(kernel)
        self.master[0x90:0xa0] = record(root)
        write_master(self.inputs / "mversion.bin", self.master)

    def build(self, *extra):
        return subprocess.run([sys.executable, TOOL, "--updater-dir", self.inputs, "--output", self.output,
                               *extra], capture_output=True, text=True)

    def test_maintenance_from_dbk(self):
        dbk, boot = synthetic_dbk()
        path = self.inputs / "donor.dbk"
        path.write_bytes(dbk)
        result = self.build("--maintenance-dbk", str(path))
        self.assertEqual(result.returncode, 0, result.stderr)
        image = self.output.read_bytes()
        logical = b"".join(image[block * RAW_BLOCK + page * RAW_PAGE:block * RAW_BLOCK + page * RAW_PAGE + PAGE]
                           for block in range(52) for page in range(64))
        self.assertEqual(logical[:0x40000], boot[:0x40000])
        self.assertEqual(logical[0x220000:0x680000], boot[0x220000:])
        for part in range(1, 9):
            entry = 0x48000 + (part - 1) * 0x30
            expected = boot[entry:entry + 0x30] if part in (1, 3, 4) else b"\xff" * 0x30
            self.assertEqual(logical[entry:entry + 0x30], expected)
        # The donor's own calibration data and model block stay out; the updater's parts stay in.
        self.assertEqual(logical[0x41000:0x41005], b"\xff" * 5)
        self.assertEqual(logical[0xe0000:0xe0000 + PAGE], self.kernel[:PAGE])
        self.assertEqual(logical[0x70000:0x70000 + PAGE], self.master[:PAGE])

    def test_maintenance_refuses_other_dbk(self):
        for model, maintenance, message in ((b"SL-C3200\0", True, "SL-C3100"), (b"SL-C3100\0", False, "update mode")):
            dbk, _ = synthetic_dbk(model, maintenance)
            path = self.inputs / "donor.dbk"
            path.write_bytes(dbk)
            result = self.build("--maintenance-dbk", str(path))
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(message, result.stderr)
            self.assertFalse(self.output.exists())

    def test_build(self):
        result = self.build()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.output.stat().st_size, RAW_BLOCK * 1024)

        with self.output.open("rb") as image:
            def raw_at(address, count):
                image.seek(address)
                return image.read(count)

            def main_at(address, count):
                page, column = divmod(address, PAGE)
                self.assertLessEqual(column + count, PAGE)
                return raw_at(page * RAW_PAGE + column, count)

            for offset in (0x60000, 0x64000):
                self.assertEqual(main_at(offset, 48), b"".join(
                    struct.pack("<II4sI", start, end, tag, 0) for start, end, tag in (
                        (0, 0x700000, b"BOOT"), (0x700000, 0x2700000, b"FSRO"),
                        (0x2700000, 0x8000000, b"FSRW"),
                    )))
            self.assertEqual(main_at(0x68030, 9), b"SL-C3100\0")
            self.assertEqual(main_at(0x70000, PAGE), self.master[:PAGE])
            self.assertEqual(main_at(0xe0000, PAGE), self.kernel[:PAGE])
            kernel_tag = struct.unpack("<3H", raw_at(7 * RAW_BLOCK + PAGE + 8, 6))
            self.assertEqual(kernel_tag, (0x100e,) * 3)
            self.assertEqual(main_at(0x700000, PAGE), self.initrd[16:])
            self.assertEqual(main_at(0x2700000, PAGE), b"\xff" * PAGE)
            self.assertEqual(raw_at(1023 * RAW_BLOCK, RAW_BLOCK), b"\xff" * RAW_BLOCK)

            # Recompute the row and column parity for the first 256 bytes of the JFFS2 node.
            rows = [0] * 16
            columns = [0] * 6
            for index, byte in enumerate(self.initrd[16:16 + 256]):
                for column in range(8):
                    if (byte >> column) & 1:
                        for bit in range(8):
                            rows[bit * 2 + ((index >> bit) & 1)] ^= 1
                        for bit in range(3):
                            columns[bit * 2 + ((column >> bit) & 1)] ^= 1
            row_bytes = sum(value << index for index, value in enumerate(rows))
            col_byte = sum(value << (index + 2) for index, value in enumerate(columns))
            spare = raw_at(56 * RAW_BLOCK + PAGE, 64)
            self.assertEqual(spare[:8], bytes((255, 255 ^ (row_bytes & 255), 255 ^ col_byte,
                                               255, 255, 255 ^ (row_bytes >> 8), 255, 255)))
            self.assertEqual(spare[8:], b"\xff" * 56)

    def test_refuses_mixed_master(self):
        self.master[0x90] ^= 1
        write_master(self.inputs / "mversion.bin", self.master)
        result = self.build()
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("mversion.bin", result.stderr)
        self.assertFalse(self.output.exists())

    def test_refuses_invalid_root_and_keeps_existing_image(self):
        initrd = bytearray(self.initrd)
        initrd[16] ^= 1
        (self.inputs / "initrd.bin").write_bytes(initrd)
        self.output.write_bytes(b"keep")
        result = self.build()
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("initrd.bin", result.stderr)
        self.assertEqual(self.output.read_bytes(), b"keep")

    def test_refuses_wrong_kernel(self):
        kernel = bytearray(self.kernel[:-16])
        payload = gzip.compress(b"Linux version synthetic\0SHARP Terrier\0", mtime=0)
        struct.pack_into("<I", kernel, 0x2c, 48 + len(payload))
        kernel[48:48 + len(payload)] = payload
        (self.inputs / "zImage.bin").write_bytes(kernel + record(kernel))
        result = self.build()
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("SL-C3100 kernel", result.stderr)
        self.assertFalse(self.output.exists())


if __name__ == "__main__":
    unittest.main()
