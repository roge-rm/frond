#!/usr/bin/env python3
"""Exercise the host importer and optionally verify the private M0 image set."""
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def run(path, *args, error=None):
    result = subprocess.run([sys.argv[1], str(path), *map(str, args)], capture_output=True, text=True)
    if error is not None:
        assert result.returncode == 1 and error in result.stderr, (path, result.stderr)
        assert not result.stdout
        return []
    assert result.returncode == 0, (path, result.stderr)
    return [line.split('\t') for line in result.stdout.splitlines()]


def synthetic(root):
    path = root / 'test.bin'
    path.write_bytes(b'invalid image')
    run(path, error='supported Microsoft Device Emulator ARM image')

    base, xip = 0x88000000, 0x88030000
    image = bytearray(96 << 20)
    struct.pack_into('<I', image, 0, 0xea000000)
    struct.pack_into('<4sI', image, xip - base + 0x40, b'ECEC', xip + 0x100)
    struct.pack_into('<II', image, xip - base + 0x108, xip, xip + 0x200)
    cpu = xip - base + 0x144
    struct.pack_into('<H', image, cpu, 0x14c)
    path.write_bytes(image)
    run(path, error='image is for x86')
    struct.pack_into('<H', image, cpu, 0x1c2)
    path.write_bytes(image)
    run(path, error='does not target Microsoft Device Emulator')
    oal = 'Microsoft DeviceEmulator'.encode('utf-16-le')
    image[0x30200:0x30200 + len(oal)] = oal
    path.write_bytes(image)
    run(path, error='does not target Microsoft Device Emulator')
    struct.pack_into('<12I', image, 0x300, 0x80000000, 0x30000000, 64, 0x84000000, 0x10000000, 32,
                     0x86000000, 0x18000000, 32, 0x88000000, 0, 96)
    path.write_bytes(image)
    run(path, error='has no known image profile')

    path.write_bytes(b'B000FF\n' + struct.pack('<IIIII', 0x80040000, 128, 0x80040000, 1, 0) + b'X')
    run(path, error='record checksum is invalid')
    path.write_bytes(bytes.fromhex('d0cf11e0a1b11ae1') + bytes(504))
    run(path, error='invalid compound file')


def fixtures(root, source, m0):
    groups = {
        'wm6pro': 'Windows Mobile 6 Professional Images (USA).msi',
        'wm6std': 'Windows Mobile 6 Standard Images (USA).msi',
        'wm61pro': 'Windows Mobile 6.1 Professional Images (USA).msi',
        'wm614pro': 'Windows Mobile 6.1.4 Professional Images (USA).msi',
        'wm65dtk': 'Windows Mobile 6.5 Professional Developer Tool Kit (USA).msi',
        'wm653dtk': 'Windows Mobile 6.5.3 Professional DTK.msi',
    }
    expected = {group: set() for group in groups}
    profiles = {}
    for line in (m0 / 'out/msi-images.sha256').read_text().splitlines():
        sha, name = line.split('  ', 1)
        group = name.split('/', 1)[0]
        expected[group].add(sha)
        row, = run(m0 / 'msi' / name)
        assert row[-1] == sha and row[0] not in profiles, row
        profiles[row[0]] = row
    assert len(profiles) == 37
    for group, package in groups.items():
        rows = run(source / package)
        assert len(rows) == len(expected[group])
        assert {row[-1] for row in rows} == expected[group]
        assert all(row == profiles[row[0]] for row in rows)

    for line in (source / 'SHA256SUMS').read_text().splitlines():
        sha, name = line.split('  ', 1)
        if not name.lower().endswith('.bin'):
            continue
        row, = run(source / name)
        assert row[-1] == sha, row
    assert row_for(profiles, 'wm61pro-classic') == ['240x320', '96 DPI', '128 MiB']
    assert row_for(profiles, 'wm6std-qvga-landscape') == ['320x240', '131 DPI', '128 MiB']
    assert row_for(profiles, 'wm65pro-wvga-landscape') == ['800x480', '192 DPI', '128 MiB']
    assert row_for(profiles, 'wm653pro-fwvga') == ['480x854', '192 DPI', '256 MiB']

    path = root / 'imported.bin'
    package = source / groups['wm6std']
    selected = 'wm6std-176x220'
    run(package, selected, path)
    if os.name == "posix":
        assert path.stat().st_mode & 0o077 == 0
    with path.open('rb') as file:
        assert hashlib.file_digest(file, 'sha256').hexdigest() == profiles[selected][-1]
    run(package, selected, path, error='new output file')
    path.unlink()
    print('38 distinct ROMs, four standalone duplicates and six SDK MSIs checked')


def row_for(profiles, name):
    return profiles[name][1:-1]


with tempfile.TemporaryDirectory(dir=Path(sys.argv[1]).resolve().parent) as tmp:
    root = Path(tmp)
    synthetic(root)
    if source := os.environ.get('DEVICE_EMULATOR_FIRMWARE'):
        fixtures(root, Path(source), Path(os.environ['DEVICE_EMULATOR_M0']))
print('Microsoft Device Emulator import checks passed')
