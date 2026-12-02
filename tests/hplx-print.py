#!/usr/bin/env python3
"""HP 360LX printing from stock Pocket Word to Frond Printer over infrared and COM1.

Pocket Word opens through Start > Run, gets a line of text, and prints it with the stock PCL driver three times:
Port Infrared to the infrared printer (IrLPT), then Serial @ 57600 and Serial @ 9600 to the serial printer. Each
job is saved, its PCL raster decoded and checked for the page set-up, a full end of page and the text's ink, and the
three jobs must be the same bytes.
Each Port choice is read back from the dialog's Port field. The serial printer takes bytes at any rate and the core
doesn't report the guest's COM1 baud, so 57600 and 9600 are told apart by that field only.

Private input: --session, else HPLX_SESSION (a calibrated stock desktop session without a card inserted). Jobs,
frames and the decoded pages go in build/hplx-print-* (mode 0700).
"""
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shutil
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('hplx_ethernet', ROOT / 'tests/hplx-ethernet.py')
hplx = importlib.util.module_from_spec(spec)
spec.loader.exec_module(hplx)

TEXT = 'frond print test'
# The Print dialog's Port list, top to bottom, and its OK button.
PORTS = {'infrared': (230, 102), 'serial-57600': (230, 116), 'serial-9600': (230, 130)}
PORT_ARROW, OK = (299, 82), (512, 27)
# The Print dialog's Port field, read back after each choice.
PORT_FIELD = (166, 73, 292, 91)


def dark(frame, box):
    x0, y0, x1, y1 = box
    return sum(frame.at(x, y) < 64 for y in range(y0, y1) for x in range(x0, x1))


def crop(frame, box):
    x0, y0, x1, y1 = box
    return bytes(frame.at(x, y) for y in range(y0, y1) for x in range(x0, x1))


def desktop_ready(frame):
    """The desktop icons and wallpaper are drawn above a taskbar with Start: the boot logo is mostly dark and a
    desktop still painting (an hourglass on white) has almost nothing."""
    return 3000 < dark(frame, (0, 0, 640, 212)) < 15000 and dark(frame, (2, 216, 54, 238)) >= 150


def pcl_page(job):
    """Decodes the PCL raster job Pocket Word's driver sends: returns (commands, rows of bytes)."""
    commands, rows, seed, at, mode = [], [], b'', 0, 0
    while at < len(job):
        if job[at] == 0x0c:
            commands.append('FF')
            at += 1
            continue
        assert job[at] == 0x1b, f'byte {at}: {job[at]:#x} outside a PCL command'
        m = re.compile(rb'\x1b([&*])([a-z])(-?\d*)([A-Za-z])').match(job, at)
        assert m, f'byte {at}: not a PCL command'
        group, kind, value, final = m.group(1).decode(), m.group(2).decode(), m.group(3).decode(), m.group(4).decode()
        at = m.end()
        name = f'{group}{kind}{final.upper()}'
        commands.append(name + value)
        if name == '*bM':
            mode = int(value)
        elif name == '*bY':
            rows += [b''] * int(value)
            seed = b''
        elif name == '*bW':
            data = job[at:at + int(value or 0)]
            at += len(data)
            row = unpack(data, mode, seed)
            rows.append(row)
            seed = row
    return commands, rows


def unpack(data, mode, seed):
    if mode == 0:
        return bytes(data)
    if mode == 2:  # TIFF PackBits
        out, i = bytearray(), 0
        while i < len(data):
            n = data[i] - 256 if data[i] > 127 else data[i]
            i += 1
            if n >= 0:
                out += data[i:i + n + 1]
                i += n + 1
            elif n != -128:
                out += bytes([data[i]]) * (1 - n)
                i += 1
        return bytes(out)
    if mode == 3:  # delta row against the seed row
        out, i, pos = bytearray(seed), 0, 0
        while i < len(data):
            count, offset = (data[i] >> 5) + 1, data[i] & 31
            i += 1
            if offset == 31:
                while True:
                    offset += data[i]
                    i += 1
                    if data[i - 1] != 255:
                        break
            pos += offset
            if len(out) < pos + count:
                out += bytes(pos + count - len(out))
            out[pos:pos + count] = data[i:i + count]
            i += count
            pos += count
        return bytes(out)
    raise AssertionError(f'PCL compression mode {mode}')


def check_job(job, path):
    """The page set-up, raster start and end, a form feed last, and ink on some rows; writes the page as a PBM."""
    commands, rows = pcl_page(job)
    assert commands[0] == '&lA2', f'no Letter page size first: {commands[:4]}'
    assert any(c.startswith('*tR') for c in commands), 'no raster resolution'
    assert any(c.startswith('*rA') for c in commands) and commands[-2:] == ['*rC', 'FF'], \
        f'raster not started, ended and fed out: {commands[-3:]}'
    width = max(len(r) for r in rows)
    ink = sum(bin(b).count('1') for r in rows for b in r)
    inked = sum(any(r) for r in rows)
    with path.open('wb') as f:
        f.write(f'P4\n{width * 8} {len(rows)}\n'.encode())
        for r in rows:
            f.write(r.ljust(width, b'\0'))
    print(f'     {len(job)} bytes, {len(rows)} raster rows, {inked} with ink, {ink} dots, {path}', flush=True)
    # One line of 14 point text at 75 dpi: about a dozen rows with ink and a few hundred dots.
    assert 8 <= inked <= 40 and ink >= 150, f'{inked} rows and {ink} dots with ink is not a line of text'


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--session', type=Path, default=os.environ.get('HPLX_SESSION'))
    parser.add_argument('--engine', choices=('fast', 'exact'), default='fast')
    parser.add_argument('--core', type=Path, default=ROOT / 'out/frond')
    parser.add_argument('--timeout-scale', type=float, default=float(os.environ.get('HPLX_TIMEOUT_SCALE', 0)),
                        help='multiplies every wait (HPLX_TIMEOUT_SCALE); by default 1 in Fast and 3 in Exact')
    args = parser.parse_args()
    scale = args.timeout_scale or (3 if args.engine == 'exact' else 1)
    if not args.session or not args.session.is_file():
        sys.exit('Give --session or HPLX_SESSION: a stock HP 360LX desktop session.')
    root = ROOT / 'build' / f'hplx-print-{args.engine}-{time.strftime("%Y%m%d-%H%M%S")}'
    root.mkdir(mode=0o700, parents=True)
    session = root / 'machine.frond'
    shutil.copyfile(args.session, session)

    client = hplx.core_control.Client(args.core, [session, '--engine', args.engine, '--emulated-time',
                                                  '--serial', 'printer', '--irda', 'printer'], root, 'core')
    hp = hplx.Hp(client, root)
    try:
        # The session reopens as a warm boot: the boot logo, then the desktop paints. Input before that lands late.
        hp.until(desktop_ready, 'the desktop never came up', '1-desktop-drawn', timeout=240 * scale)
        desktop = hp.settle('1-desktop', timeout=240 * scale)
        hp.tap(22, 228)
        assert hp.changed(desktop, timeout=10 * scale, box=(0, 120, 120, 212), least=2000), 'the Start menu did not open'
        menu = hp.settle('2-start-menu')
        hp.keys('r')
        assert hp.changed(menu, timeout=10 * scale), 'Run did not open from the Start menu'
        hp.wait(1)
        hp.type('pword')
        hp.keys('enter')
        word = hp.settle('3-pocket-word', differs=desktop, timeout=240 * scale)
        hp.type(TEXT)
        typed = hp.settle('4-typed', differs=word, timeout=240 * scale)
        jobs, fields = {}, {}
        for step, (port, (x, y)) in enumerate(PORTS.items(), 5):
            source = 'irprinter' if port == 'infrared' else 'serialprinter'
            hp.keys('ctrl+p')
            assert hp.changed(typed, timeout=10 * scale, box=(80, 15, 560, 190), least=3000), 'the Print dialog did not open'
            dialog = hp.settle(f'{step}-print-{port}', timeout=240 * scale)
            hp.tap(*PORT_ARROW)
            assert hp.changed(dialog, timeout=10 * scale, box=(165, 92, 312, 140), least=500), 'the Port list did not open'
            hp.tap(x, y)
            chosen = hp.settle(f'{step}-port-{port}', timeout=240 * scale)
            # Each choice must show its own text in the Port field, so the job went to the port it says.
            fields[port] = crop(chosen, PORT_FIELD)
            assert dark(chosen, PORT_FIELD) > 200, f'{port}: no text in the Port field'
            assert fields[port] not in [v for k, v in fields.items() if k != port], f'{port}: the Port field did not change'
            hp.tap(*OK)
            end = time.monotonic() + 180 * scale
            while not re.search(r'ready bytes=[1-9]', state := client.ok(source, 'status')):
                assert time.monotonic() < end, f'{port}: no job held: {state}'
                time.sleep(1)
            print(f'{port}: {state}', flush=True)
            path = root / f'{port}.prn'
            client.ok(source, f'save {path}')
            assert path.is_file(), f'{port}: the job was not saved'
            jobs[port] = path.read_bytes()
            check_job(jobs[port], root / f'{port}.pbm')
            # The caret blinks, so a few pixels may differ.
            hp.until(lambda f: f.differs(typed, (0, 0, 640, 212)) <= 40, f'{port}: Pocket Word did not come back after printing',
                     f'{step}-printed-{port}', timeout=240 * scale)
        assert len(set(jobs.values())) == 1, 'the jobs over infrared and serial differ'
        assert len(set(fields.values())) == len(PORTS), 'two Port choices showed the same field'
        print(f'ok   HP 360LX printing: Pocket Word PCL job of {len(jobs["infrared"])} bytes over infrared (IrLPT), '
              'COM1 at 57600 and COM1 at 9600', flush=True)
    finally:
        try:
            client.request('quit')
            client.process.wait(timeout=30)
        finally:
            client.close()


if __name__ == '__main__':
    main()
