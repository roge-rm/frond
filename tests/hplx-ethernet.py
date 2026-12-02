#!/usr/bin/env python3
"""HP 360LX PC Card Ethernet with Microsoft's CE 2.0 Ethernet files, installed as the readme says.

The five SH-3 files (arp.dll, dhcp.dll, ndis.dll, ne2000.dll, network.cpl) go on a CF card. Stock Explorer, driven
by key and pen replay, shows all files, copies them from \\Storage Card to \\Windows, then the machine warm resets,
the Ethernet card goes in, the driver's IP Settings dialog is closed with OK (DHCP) and the card state must show a
DHCP lease of 10.0.2.15 from Frond's network.

Private inputs: --session, else HPLX_SESSION (a calibrated stock desktop session without a card inserted);
--drivers, else FROND_HPLX_ETHERNET, the folder with the five files. Needs mtools for the CF image. Frames and logs
go in build/hplx-ethernet-* (mode 0700).
"""
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('core_control', ROOT / 'tests/core-control.py')
core_control = importlib.util.module_from_spec(spec)
spec.loader.exec_module(core_control)

FILES = ('arp.dll', 'dhcp.dll', 'ndis.dll', 'ne2000.dll', 'network.cpl')
# The keyboard from the top left as on its key art; replay key ids are 17 + index, and 78 + index - 50 from 50 on.
KEYS = ['esc', '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 'bksp', '`', 'q', 'w', 'e', 'r', 't', 'y',
        'u', 'i', 'o', 'p', '[', ']', '\\', 'tab', 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', "'", 'enter',
        'shift', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 'up', 'rshift', 'ctrl', 'win', 'alt', 'f10',
        'space', 'ralt', 'del', 'left', 'down', 'right']


def key_id(name):
    index = KEYS.index(name)
    return 17 + index if index < 50 else 78 + index - 50


def cf_image(path, drivers):
    """A 16 MiB card: an MBR with one FAT16 partition at sector 2048 holding the five files."""
    sectors = 16 << 11
    with path.open('wb') as f:
        f.truncate(sectors * 512)
        mbr = bytearray(512)
        mbr[446:462] = struct.pack('<B3sB3sII', 0, b'\x00\x02\x00', 6, b'\xfe\xff\xff', 2048, sectors - 2048)
        mbr[510:512] = b'\x55\xaa'
        f.write(mbr)
    subprocess.run(['mformat', '-i', f'{path}@@1M', '-v', 'ETHERNET', '::'], check=True)
    subprocess.run(['mcopy', '-i', f'{path}@@1M', *[str(drivers / name) for name in FILES], '::/'], check=True)


class Hp:
    def __init__(self, client, root):
        self.client, self.root, self.replays = client, root, 0

    def play(self, lines, timeout=120):
        self.replays += 1
        path = self.root / f'replay-{self.replays}'
        path.write_text('\n'.join(lines) + '\n')
        self.client.ok('input-replay', str(path), code='loaded')
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            _, state, _ = self.client.request('replay-state')
            if state in ('finished', 'paused'):
                return
            time.sleep(0.05)
        raise AssertionError('replay did not finish')

    def keys(self, *chords):
        """Each chord is a key name or names joined with +, pressed together."""
        lines, at = [], 0
        for chord in chords:
            names = chord.split('+') if chord != '+' else [chord]
            for name in names:
                lines.append(f'{at} key-down {key_id(name)}')
                at += 40
            at += 80
            for name in reversed(names):
                lines.append(f'{at} key-up {key_id(name)}')
                at += 40
            at += 150
        self.play(lines)

    def type(self, text):
        self.keys(*['space' if c == ' ' else "shift+'" if c == '"' else c for c in text])

    def tap(self, x, y):
        self.play([f'0 pen-down {x} {y}', '120 pen-up'])

    def snap(self, name):
        path = self.root / f'{name}.png'
        path.unlink(missing_ok=True)
        self.play([f'0 snapshot "{path}"'])
        self.client.request('replay-snapshots')
        print(path, flush=True)

    def wait(self, seconds, name=None):
        time.sleep(seconds)
        if name:
            self.snap(name)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--session', type=Path, default=os.environ.get('HPLX_SESSION'))
    parser.add_argument('--drivers', type=Path, default=os.environ.get('FROND_HPLX_ETHERNET'))
    parser.add_argument('--engine', choices=('fast', 'exact'), default='fast')
    parser.add_argument('--core', type=Path, default=ROOT / 'out/frond')
    args = parser.parse_args()
    if not args.session or not args.session.is_file():
        sys.exit('Give --session or HPLX_SESSION: a stock HP 360LX desktop session.')
    if not args.drivers or not all((args.drivers / name).is_file() for name in FILES):
        sys.exit('Give --drivers or FROND_HPLX_ETHERNET: the folder with ' + ', '.join(FILES) + '.')
    if not shutil.which('mformat') or not shutil.which('mcopy'):
        sys.exit('mtools (mformat, mcopy) is needed for the CF image.')
    root = ROOT / 'build' / f'hplx-ethernet-{args.engine}-{time.strftime("%Y%m%d-%H%M%S")}'
    root.mkdir(mode=0o700, parents=True)
    session = root / 'machine.frond'
    shutil.copyfile(args.session, session)
    card = root / 'card.img'
    cf_image(card, args.drivers)

    client = core_control.Client(args.core, [session, '--engine', args.engine, '--emulated-time', '--cf', card],
                                 root, 'core')
    hp = Hp(client, root)
    try:
        hp.wait(30, '1-desktop')
        # Start > Run "\Storage Card".
        hp.tap(22, 228)
        hp.wait(2)
        hp.keys('r')
        hp.wait(2)
        hp.type('"\\storage card"')
        hp.keys('enter')
        hp.wait(10, '2-storage-card')
        # View > Options > Show all files, OK: the .dll and .cpl files are hidden otherwise.
        hp.tap(100, 12)
        hp.wait(1.5)
        hp.tap(120, 175)
        hp.wait(2)
        hp.tap(181, 95)
        hp.wait(0.5)
        hp.tap(452, 26)
        hp.wait(5, '3-all-files')
        hp.tap(400, 150)
        hp.keys('ctrl+a')
        hp.wait(0.5)
        hp.keys('ctrl+c')
        hp.wait(1, '4-copied')
        # The address bar to \Windows, then paste.
        hp.tap(300, 36)
        hp.keys('ctrl+a')
        hp.type('\\windows')
        hp.keys('enter')
        hp.wait(15, '5-windows')
        hp.tap(300, 130)
        hp.keys('ctrl+v')
        hp.wait(50, '6-pasted')
        # Warm reset, then the card.
        client.ok('reset')
        hp.wait(45, '7-after-reset')
        state = client.ok('hp-pc-card', 'ethernet')
        assert state.startswith('ethernet'), state
        hp.wait(30, '8-ip-settings')
        # The driver's IP Settings dialog: OK keeps DHCP.
        hp.tap(508, 18)
        end = time.monotonic() + 90
        while 'lease=' not in (state := client.ok('hp-pc-card')):
            assert time.monotonic() < end, f'no DHCP lease: {state}'
            time.sleep(1)
        hp.snap('9-online')
        print('card:', state, flush=True)
        counts = dict(re.findall(r'(\w+)=(\S+)', state))
        assert counts['lease'] == '10.0.2.15', state
        assert int(counts['tx']) >= 2 and int(counts['rx']) >= 2, state
        print('ok   HP 360LX PC Card Ethernet: NE2000 driver from \\Windows, DHCP lease 10.0.2.15', flush=True)
    finally:
        try:
            client.request('quit')
            client.process.wait(timeout=30)
        finally:
            client.close()


if __name__ == '__main__':
    main()
