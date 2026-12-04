#!/usr/bin/env python3
"""Boot a stock SIBO ROM, check RAM across a fresh process and both resets."""
import argparse
import os
from pathlib import Path
import struct
import subprocess
import sys
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from palm_boot import CORE, Core, reset_recipe, session_file, setup_device

HEADER = struct.Struct('<II32sII5QI')
MARKER = b'Frond SIBO session RAM'


def read_session(path, device, rom, ram_bytes):
    data = session_file(path).read_bytes()
    magic, version, name, display, configured_ram, metadata, nor, nand, ram, state, media = HEADER.unpack_from(data)
    assert magic == 0x19800819 and version in (7, 8, 9)
    assert name.rstrip(b'\0').decode() == device and display == 12
    assert (nor, configured_ram, ram) == (len(rom), ram_bytes, ram_bytes)
    assert nand == state == media == 0
    payload = zlib.decompress(data[HEADER.size:])
    assert len(payload) == metadata + nor + ram and payload[metadata:metadata + nor] == rom
    return data[:HEADER.size], payload[:-ram], payload[-ram:]


def save(core, path):
    core.send(f'save-session "{path}"', 'wrote session')


def reject(path, message, *args):
    run = subprocess.run([str(CORE), str(path), *args], capture_output=True, text=True, timeout=15,
                         env={**os.environ, 'SDL_VIDEODRIVER': 'dummy', 'SDL_AUDIODRIVER': 'dummy'})
    assert run.returncode != 0 and message in run.stderr, run.stdout + run.stderr


def run(device, rom_path, root, ram_kib):
    ram_bytes = ram_kib << 10
    rom = rom_path.read_bytes()
    other = 'acorn-pocket-book-2' if device == 'psion-3a' else 'psion-3a'
    reject(rom_path, 'SIBO firmware does not match', '--device', other)
    reject(rom_path, 'unsupported RAM size', '--ram-kib', '384')
    damaged = root / 'damaged.rom'
    corrupted = bytearray(rom)
    corrupted[len(rom) // 2] ^= 1
    damaged.write_bytes(corrupted)
    reject(damaged, 'SIBO firmware does not match', '--device', device)
    damaged.unlink()

    original = root / 'original'
    # Start through automatic native ROM detection.
    core = Core([rom_path, '--ram-kib', ram_kib], root / 'import.log')
    try:
        setup_device(device, core, root)
        save(core, original)
    finally:
        assert core.close() == 0
    header, prefix, ram = read_session(original, device, rom, ram_bytes)

    # With less RAM the ROM reuses the free memory during a warm boot.
    marked = original
    marker = slice(0, 0)
    if ram_kib >= 1024:
        page_size = 4096
        page = next(at for at in range(len(ram) * 3 // 4, len(ram) // 2 - 1, -page_size)
                    if ram.count(ram[at], at, at + page_size) == page_size)
        offset = page + page_size // 2
        marker = slice(offset, offset + len(MARKER))
        marked = root / 'marked.frond'
        payload = prefix + ram[:marker.start] + MARKER + ram[marker.stop:]
        marked.write_bytes(header + zlib.compress(payload))

    core = Core([marked], root / 'reload.log')
    try:
        (root / 'reload').mkdir()
        setup_device(device, core, root / 'reload')
        for phase, reset, keep in (('reload', None, True), ('soft', False, True), ('hard', True, False)):
            phase_root = root / phase
            if reset is not None:
                phase_root.mkdir()
                reset_recipe(device)(core, phase_root, reset)
            output = root / f'after-{phase}'
            save(core, output)
            _, _, restored = read_session(output, device, rom, ram_bytes)
            if marked != original:
                assert restored[marker] == (MARKER if keep else ram[marker]), phase
    finally:
        assert core.close() == 0

    truncated = root / 'short-ram.frond'
    fields = list(HEADER.unpack(header))
    fields[8] -= 1
    truncated.write_bytes(HEADER.pack(*fields) + zlib.compress(prefix + ram[:-1]))
    reject(truncated, 'SIBO session requires matching firmware and a complete RAM image')
    truncated.unlink()

    assert rom_path.read_bytes() == rom
    print(f'{device}: import, fresh process, soft reset and hard reset passed at {ram_kib} KiB')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('device', choices=('psion-3a', 'acorn-pocket-book-2'))
    parser.add_argument('rom', type=Path)
    parser.add_argument('evidence', type=Path)
    parser.add_argument('--ram-kib', type=int, choices=(256, 512, 1024, 2048), default=2048)
    args = parser.parse_args()
    args.evidence.mkdir(mode=0o700, parents=True)
    run(args.device, args.rom, args.evidence.resolve(), args.ram_kib)


if __name__ == '__main__':
    main()
