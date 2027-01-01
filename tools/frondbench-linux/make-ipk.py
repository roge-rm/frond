#!/usr/bin/env python3
"""Packs FrondBench for Linux as an .ipk with a launcher icon, the same bytes every time.

  make-ipk.py PROGRAM VERSION OUTPUT
"""
import gzip
import io
import struct
import sys
import tarfile
import zlib
from pathlib import Path

DATE = 1767225600  # 2026-01-01, for every file
ROOT = 'opt/QtPalmtop'


def icon(size):
    """A stopwatch, drawn as points in and out of a few circles, smoothed 4 times each way."""
    def colour(x, y):
        dx, dy = x - .5, y - .56
        far = (dx * dx + dy * dy) ** .5
        if far < .28:
            hand = abs(dx - dy * -.6) < .035 and dy < .03 and far < .24
            return (0xd0, 0x40, 0x30) if hand or far < .05 else (0xf8, 0xf8, 0xf4)
        if far < .38 or (abs(dx) < .05 and .1 < y < .2) or (abs(dx) < .12 and .04 < y < .12):
            return (0x2c, 0x5c, 0x48)
        return None

    rows = b''
    for py in range(size):
        rows += b'\0'
        for px in range(size):
            points = [colour((px + (i + .5) / 4) / size, (py + (j + .5) / 4) / size) for i in range(4) for j in range(4)]
            inside = [p for p in points if p]
            mean = [sum(p[k] for p in inside) // len(inside) if inside else 0 for k in range(3)]
            rows += bytes((*mean, len(inside) * 255 // 16))

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', size, size, 8, 6, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(rows, 9)) + chunk(b'IEND', b''))


def tar_gz(files):
    """files is (name, mode, bytes)."""
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode='w', format=tarfile.GNU_FORMAT) as tar:
        for name, mode, data in files:
            entry = tarfile.TarInfo('./' + name)
            entry.mode, entry.mtime = mode, DATE
            entry.uname = entry.gname = 'root'
            entry.size = len(data)
            tar.addfile(entry, io.BytesIO(data))
    return gzip.compress(raw.getvalue(), 9, mtime=0)


def main():
    program, version, output = Path(sys.argv[1]).read_bytes(), sys.argv[2], Path(sys.argv[3])
    desktop = ('[Desktop Entry]\nExec=frondbench\nIcon=FrondBench\nType=Application\nName=FrondBench\n'
               'Display=640x480/144dpi,480x640/144dpi\nHidePrivilege=1\n').encode()
    # No folder entries: the installer would give the system's own folders their mode.
    data = [
        (f'{ROOT}/bin/frondbench', 0o755, program),
        (f'{ROOT}/pics/FrondBench.png', 0o644, icon(32)),
        (f'{ROOT}/pics144/FrondBench.png', 0o644, icon(64)),
        (f'{ROOT}/apps/Applications/frondbench.desktop', 0o644, desktop)]
    kilobytes = sum(-(-len(d) // 1024) for _, _, d in data)
    control = (f'Package: frondbench\nInstalled-Size: {kilobytes}k\nFilename: ./{output.name}\nVersion: {version}\n'
               'Depends:\nPriority: optional\nSection: qpe\nMaintainer: Frond\nArchitecture: arm\n'
               'Description: Times the processor, memory, screen and disks\n').encode()
    output.write_bytes(tar_gz([('debian-binary', 0o644, b'2.0\n'), ('data.tar.gz', 0o644, tar_gz(data)),
                               ('control.tar.gz', 0o644, tar_gz([('control', 0o644, control)]))]))


if __name__ == '__main__':
    main()
