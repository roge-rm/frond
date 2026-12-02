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
import zlib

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

    def frame(self, name='frame'):
        """The screen now as a Frame; named frames stay as evidence."""
        self.snap(name)
        return Frame(self.root / f'{name}.png')

    def until(self, done, what, name, timeout=240):
        """Snaps the screen every second until done(frame) holds, then keeps that frame as name."""
        end = time.monotonic() + timeout
        while True:
            frame = self.frame()
            if done(frame):
                (self.root / 'frame.png').replace(self.root / f'{name}.png')
                print(self.root / f'{name}.png', flush=True)
                return frame
            assert time.monotonic() < end, f'{what} after {timeout} s, see {self.root / "frame.png"}'
            time.sleep(1)

    def changed(self, before, timeout=5, box=None, least=1):
        """True once at least least pixels in box (x0, y0, x1, y1; all by default) differ from before."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self.frame().differs(before, box) >= least:
                return True
            time.sleep(0.5)
        return False

    def settle(self, name, differs=None, timeout=240):
        """Waits until the screen stays the same for three snaps in a row (and differs from differs if given). A few
        pixels may change: a text caret blinks."""
        last, same = None, 0

        def still(frame):
            nonlocal last, same
            same = same + 1 if last is not None and frame.differs(last) <= 40 else 0
            last = frame
            return same >= 2 and (differs is None or frame.differs(differs) > 40)
        return self.until(still, 'the screen never settled', name, timeout)


class Frame:
    """An 8-bit RGBA snapshot, read with zlib, as grey levels."""

    def __init__(self, path):
        data = path.read_bytes()
        at, idat = 8, b''
        while at < len(data):
            length, kind = struct.unpack('>I4s', data[at:at + 8])
            body = data[at + 8:at + 8 + length]
            if kind == b'IHDR':
                self.width, self.height, depth, colour = struct.unpack('>IIBB', body[:10])
                assert (depth, colour) == (8, 6), 'snapshots are 8-bit RGBA'
            elif kind == b'IDAT':
                idat += body
            at += 12 + length
        raw, stride, rows, prior = zlib.decompress(idat), self.width * 4, [], bytearray(self.width * 4)
        for y in range(self.height):
            kind, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
            for i in range(stride):
                a, b = line[i - 4] if i >= 4 else 0, prior[i]
                c = prior[i - 4] if i >= 4 else 0
                if kind == 1: line[i] = (line[i] + a) & 255
                elif kind == 2: line[i] = (line[i] + b) & 255
                elif kind == 3: line[i] = (line[i] + (a + b) // 2) & 255
                elif kind == 4:
                    p = a + b - c
                    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                    line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
            rows.append(bytes(line))
            prior = line
        self.pixels = b''.join(bytes((r[x] + r[x + 1] + r[x + 2]) // 3 for x in range(0, stride, 4)) for r in rows)

    def at(self, x, y):
        return self.pixels[y * self.width + x]

    def differs(self, other, box=None):
        """How many pixels in box differ from other."""
        x0, y0, x1, y1 = box or (0, 0, self.width, self.height)
        return sum(self.at(x, y) != other.at(x, y) for y in range(y0, y1) for x in range(x0, x1))

    def area(self, bottom):
        """The rows above bottom, for comparing screens without the taskbar clock."""
        return self.pixels[:bottom * self.width]

    def dark_run(self, top, bottom):
        """The longest dark row run between top and bottom: a title bar is most of the width."""
        best = 0
        for y in range(top, bottom):
            run = 0
            for x in range(self.width):
                run = run + 1 if self.at(x, y) < 64 else 0
                best = max(best, run)
        return best

    def selected_labels(self):
        """Explorer's selected icon labels: dark boxes 10 to 17 rows tall with light text, counted once each."""
        dark = lambda x, y: self.at(x, y) < 64
        runs = set()
        for y in range(40, self.height - 26):
            run = 0
            for x in range(self.width + 1):
                if x < self.width and dark(x, y):
                    run += 1
                    continue
                if run >= 20:
                    runs.add((y, x - run, run))
                run = 0
        boxes = set()
        for y, x, run in runs:
            for depth in range(10, 18):
                if (y + depth, x, run) in runs and all(dark(x, v) and dark(x + run - 1, v) for v in range(y, y + depth)) \
                        and any(self.at(u, v) >= 192 for v in range(y + 1, y + depth) for u in range(x + 1, x + run - 1)):
                    boxes.add((x, y))
        # One label matches at a few top and bottom rows; keep one box per label.
        kept = []
        for x, y in sorted(boxes):
            if not any(x == u and abs(y - v) < 8 for u, v in kept):
                kept.append((x, y))
        return len(kept)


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
        # The machine resumes and mounts the card first, with nothing on screen to show it; input sent sooner is
        # queued and lands late, so this one wait stays on the clock.
        hp.wait(30)
        desktop = hp.settle('1-desktop')
        # Start > Run "\Storage Card".
        hp.tap(22, 228)
        assert hp.changed(desktop, timeout=10, box=(0, 120, 120, 212), least=2000), 'the Start menu did not open'
        menu = hp.settle('1-start-menu')
        hp.keys('r')
        assert hp.changed(menu, timeout=10), 'Run did not open from the Start menu'
        hp.wait(1)
        hp.type('"\\storage card"')
        hp.keys('enter')
        hp.settle('2-storage-card', differs=desktop)
        # Select all; Explorer hides .dll and .cpl files, so if they aren't there turn on View > Options > Show all
        # files and select again.
        hp.tap(400, 150)
        hp.keys('ctrl+a')
        if hp.settle('3-selected').selected_labels() != len(FILES):
            hp.tap(100, 12)
            hp.wait(1.5)
            hp.tap(120, 175)
            hp.wait(2)
            hp.tap(181, 95)
            hp.wait(0.5)
            hp.tap(452, 26)
            hp.settle('3-all-files')
            hp.tap(400, 150)
            hp.keys('ctrl+a')
        selected = hp.settle('4-selected').selected_labels()
        assert selected == len(FILES), f'Explorer shows {selected} of the {len(FILES)} files on the card selected'
        hp.keys('ctrl+c')
        hp.wait(1)
        # The address bar to \Windows, then paste; the pasted files come up selected.
        hp.tap(300, 36)
        hp.keys('ctrl+a')
        hp.type('\\windows')
        hp.keys('enter')
        hp.settle('5-windows')
        hp.tap(300, 130)
        hp.keys('ctrl+v')
        hp.until(lambda f: f.selected_labels() == len(FILES), f'the {len(FILES)} files never showed as pasted in '
                 '\\Windows (the copy failed)', '6-pasted')
        # Warm reset, back to the same desktop, then the card.
        client.ok('reset')
        hp.until(lambda f: f.area(212) == desktop.area(212), 'no desktop after the warm reset', '7-after-reset')
        state = client.ok('hp-pc-card', 'ethernet')
        assert state.startswith('ethernet'), state
        # The driver's IP Settings dialog has a title bar across most of the screen.
        hp.until(lambda f: f.dark_run(4, 30) > 300, 'no IP Settings dialog: the NE2000 driver did not load',
                 '8-ip-settings')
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
