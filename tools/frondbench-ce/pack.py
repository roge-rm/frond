#!/usr/bin/env python3
"""Makes a Windows CE exe from a MIPS or SH-3 ELF file linked with link.ld: pack.py ELF EXE MAJOR.MINOR"""
import struct
import sys
from pathlib import Path

BASE = 0x10000
MACHINES = {8: 0x166, 42: 0x1a2}       # R4000 and SH-3, by the ELF machine
FLAGS = {'.text': 0x60000020, '.data': 0xc0000040, '.bss': 0xc0000080}

elf = Path(sys.argv[1]).read_bytes()
major, minor = map(int, sys.argv[3].split('.'))
if elf[:6] != b'\x7fELF\x01\x01':
    sys.exit(f'{sys.argv[1]}: not a 32-bit little-endian ELF file')
machine = MACHINES[struct.unpack_from('<H', elf, 18)[0]]
entry, _, table = struct.unpack_from('<III', elf, 24)
stride, count, names = struct.unpack_from('<HHH', elf, 46)
sections = [struct.unpack_from('<10I', elf, table + i * stride) for i in range(count)]
headers, body, total, sizes = b'', b'', 0, {}
for name_at, kind, flags, address, offset, size, *_ in sections:
    if not flags & 2 or not size:
        continue
    at = sections[names][4] + name_at
    name = elf[at:elf.index(b'\0', at)].decode()
    if name not in FLAGS or address % 4096:
        sys.exit(f'{sys.argv[1]}: section {name} at {address:#x} has no place in the exe')
    data = b'' if kind == 8 else elf[offset:offset + size]
    data += bytes(-len(data) % 512)
    headers += struct.pack('<8sIIII12xI', name.encode(), size, address - BASE, len(data), 512 + len(body) if data else 0, FLAGS[name])
    body += data
    sizes[name] = (address - BASE, len(data) or size)
    total = address - BASE + size + 4095 & ~4095
code, data, bss = (sizes.get(name, (0, 0)) for name in FLAGS)
# The import table is first in .data.
folders = bytearray(128)
struct.pack_into('<II', folders, 8, data[0], 40)
optional = struct.pack('<HBB9I6H4I2H6I', 0x10b, 5, 0, code[1], data[1], bss[1], entry - BASE, code[0], data[0], BASE, 4096, 512,
                       major, minor, 0, 0, major, minor, 0, total, 512, 0, 9, 0, 65536, 4096, 65536, 4096, 0, 16) + folders
pe = struct.pack('<4sHHIIIHH', b'PE\0\0', machine, len(sizes), 0, 0, 0, len(optional), 0x103) + optional + headers
exe = b'MZ' + bytes(58) + struct.pack('<I', 128) + bytes(64) + pe
if len(exe) > 512:
    sys.exit('the headers are too long')
Path(sys.argv[2]).write_bytes(exe.ljust(512, b'\0') + body)
