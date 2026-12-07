#!/usr/bin/env python3
"""Inspect HP iPAQ h4350 firmware from SP28375.exe or dx11003u.nbf."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

from wince_rom_compression import decompress

DEVICE = 'hp-ipaq-h4350'
NBF_HEADER = 0x26
PAYLOAD_SIZE = 0x01bf4000
ROM_BASE = 0x80000000
# XIP region starts in HP's 1.10.03 ENG image.
REGION_OFFSETS = (0, 0x180000, 0x380000, 0x670000, 0xc00000, 0x1050000, 0x1400000, 0x15f0000)
DOC_WRITER = Path(__file__).resolve().parents[1] / 'build/out/ipaq-h4350-doc'
DOC_IMAGE_SIZE = 1024 * 32 * 1056


def read_bounded(path, size):
    with path.open('rb') as source:
        return source.read(size + 1)


def read_nbf(path):
    with path.open('rb') as source:
        if source.read(2) != b'MZ':
            source.seek(0)
            return source.read(NBF_HEADER + PAYLOAD_SIZE + 1)
    cmd = ['cabextract', '-q', '-p', '-F', 'dx11003u.nbf', str(path.resolve())]
    try:
        with subprocess.Popen(cmd, stdout=subprocess.PIPE) as process:
            try:
                nbf = process.stdout.read(NBF_HEADER + PAYLOAD_SIZE + 1)
            finally:
                process.stdout.close()
            if len(nbf) > NBF_HEADER + PAYLOAD_SIZE or process.wait():
                raise ValueError('Could not extract dx11003u.nbf from the HP h4350 updater.')
            return nbf
    except FileNotFoundError:
        raise ValueError('Install cabextract to open SP28375.exe, or supply dx11003u.nbf.') from None


def read_payload(nbf):
    if nbf[:15] != b'hp iPAQ h4350\0\0':
        raise ValueError('Choose firmware for the HP iPAQ h4350 (SP28375.exe or dx11003u.nbf).')
    if len(nbf) != NBF_HEADER + PAYLOAD_SIZE or int.from_bytes(nbf[34:38], 'little') != PAYLOAD_SIZE:
        raise ValueError('The HP iPAQ h4350 NBF has an invalid payload size.')
    if nbf[15:30].rstrip(b'\0') != b'1.10.03 ENG':
        raise ValueError('Choose HP iPAQ h4350 ROM 1.10.03 ENG.')
    return memoryview(nbf)[NBF_HEADER:]


def read_xip(payload):
    regions = []
    registry = None
    for index, offset in enumerate(REGION_OFFSETS):
        limit = REGION_OFFSETS[index + 1] if index + 1 < len(REGION_OFFSETS) else len(payload)
        if payload[offset + 0x40:offset + 0x44] != b'ECEC':
            raise ValueError(f'Missing XIP signature at 0x{ROM_BASE + offset:08x}.')
        header = struct.unpack_from('<I', payload, offset + 0x44)[0] - ROM_BASE
        if not offset <= header <= limit - 84:
            raise ValueError('XIP ROM header is outside its region.')
        start, end, modules = struct.unpack_from('<3I', payload, header + 8)
        files, = struct.unpack_from('<I', payload, header + 0x30)
        file_table = header + 84 + 32 * modules
        if start != ROM_BASE + offset or not ROM_BASE + header < end <= ROM_BASE + limit:
            raise ValueError('Invalid XIP region address range.')
        if file_table + 28 * files > end - ROM_BASE:
            raise ValueError('XIP table is outside its region.')

        regions.append({'start': start, 'end': end, 'modules': modules, 'files': files})
        for entry in range(file_table, file_table + 28 * files, 28):
            size, packed, name, address = struct.unpack_from('<4I', payload, entry + 12)
            if not start <= name < end or not start <= address <= end or packed > end - address:
                raise ValueError('XIP file is outside its region.')
            # Only default.fdf is needed for the import check.
            if payload[name - ROM_BASE:min(end - ROM_BASE, name - ROM_BASE + 12)] == b'default.fdf\0':
                if registry is not None or not 0 < size <= 1 << 20:
                    raise ValueError('Invalid default.fdf entry.')
                data = payload[address - ROM_BASE:address - ROM_BASE + packed]
                registry = bytes(data) if size == packed else decompress(data, size)
    if registry is None:
        raise ValueError('The ROM does not contain default.fdf.')
    return regions, registry


def boot_inputs(ipl, bootloader):
    if ipl is None and bootloader is None:
        return b'', b''
    if ipl is None or bootloader is None:
        raise ValueError('Supply both the h4350 IPL and bootloader for cold boot.')
    reset = read_bounded(ipl, 8192)
    if len(reset) == 8192 and (
        reset[:1024] == reset[1024:2048] == reset[6144:7168] == reset[7168:]
        and reset[2048:6144] == bytes(4096)
    ):
        reset = reset[:1024]
    if len(reset) != 1024 or reset[:4] != b'\x12\x03\xa0\xe3':
        raise ValueError('Choose the h4350 1 KiB IPL or its 8 KiB reset window.')
    loader = read_bounded(bootloader, 256 << 10)
    if len(loader) != 256 << 10 or b'Dextrous' not in loader or b'BIPO' not in loader:
        raise ValueError('Choose the 256 KiB h4350 BDK0 bootloader dump.')
    return reset, loader


def write_doc(destination, writer, payload, reset, loader):
    with tempfile.NamedTemporaryFile(dir=destination.parent) as output:
        try:
            subprocess.run([str(writer.resolve())], input=b''.join((payload, reset, loader)),
                           stdout=output, check=True)
        except FileNotFoundError:
            raise ValueError('Build the DOC writer with make ipaq-h4350-doc.') from None
        except subprocess.CalledProcessError:
            raise ValueError('Could not build the h4350 DOC image.') from None
        size = os.fstat(output.fileno()).st_size
        if size != DOC_IMAGE_SIZE:
            raise ValueError('The h4350 DOC writer returned an invalid image size.')
        os.link(output.name, destination)
        return size


def inspect_firmware(path, ipl=None, bootloader=None, doc_image=None, doc_writer=DOC_WRITER):
    nbf = read_nbf(path)
    payload = read_payload(nbf)
    regions, registry = read_xip(payload)
    reset, loader = boot_inputs(ipl, bootloader)
    report = {
        'device': DEVICE,
        'route': 'cold-boot' if reset else 'direct-kernel',
        'nbf_sha256': hashlib.sha256(nbf).hexdigest(),
        'payload_bytes': len(payload),
        'xip_regions': regions,
        'default_fdf': {'bytes': len(registry), 'sha256': hashlib.sha256(registry).hexdigest()},
    }
    if doc_image is not None:
        report['doc_image'] = {'bytes': write_doc(doc_image, doc_writer, payload, reset, loader)}
    return report, registry


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('firmware', type=Path)
    parser.add_argument('--ipl', type=Path, help='1 KiB IPL or 8 KiB reset window')
    parser.add_argument('--bootloader', type=Path, help='256 KiB BDK0 dump')
    parser.add_argument('--default-fdf', type=Path, help='save the decoded registry to a new file')
    parser.add_argument('--doc-image', type=Path, help='build a staged DiskOnChip image in a new file')
    parser.add_argument('--doc-writer', type=Path, default=DOC_WRITER, help='path to the built DOC writer')
    args = parser.parse_args()
    try:
        report, registry = inspect_firmware(args.firmware, args.ipl, args.bootloader, args.doc_image,
                                            args.doc_writer)
        if args.default_fdf:
            with args.default_fdf.open('xb') as output:
                output.write(registry)
    except (OSError, ValueError, struct.error) as error:
        parser.exit(1, f'{error}\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
