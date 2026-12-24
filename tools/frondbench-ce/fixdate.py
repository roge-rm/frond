#!/usr/bin/env python3
"""Sets the dates and the checksum in an exe to zero so builds repeat."""
import struct
import sys
from pathlib import Path

path = Path(sys.argv[1])
data = bytearray(path.read_bytes())
pe = struct.unpack_from('<I', data, 0x3c)[0]
if data[pe:pe + 4] != b'PE\0\0':
    sys.exit(f'{path}: not a Windows program')
struct.pack_into('<I', data, pe + 8, 0)
struct.pack_into('<I', data, pe + 24 + 64, 0)

# Each folder of the resources has its own date.
resources = struct.unpack_from('<I', data, pe + 24 + 96 + 2 * 8)[0]
count, optional = struct.unpack_from('<H', data, pe + 6)[0], struct.unpack_from('<H', data, pe + 20)[0]
base = None
for i in range(count):
    size, address, raw, offset = struct.unpack_from('<IIII', data, pe + 24 + optional + i * 40 + 8)
    if resources and address <= resources < address + max(size, raw):
        base = offset + resources - address


def fix(folder):
    struct.pack_into('<I', data, folder + 4, 0)
    named, numbered = struct.unpack_from('<HH', data, folder + 12)
    for entry in range(named + numbered):
        target = struct.unpack_from('<I', data, folder + 16 + entry * 8 + 4)[0]
        if target & 0x80000000:
            fix(base + (target & 0x7fffffff))


if base is not None:
    fix(base)
path.write_bytes(data)
