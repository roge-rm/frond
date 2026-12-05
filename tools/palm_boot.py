"""Frame checks and setup taps shared by ROM tests and the private app runner."""
import os
import functools
import hashlib
import shutil
import subprocess
import threading
import struct
import time
import zlib

from guest_process import stop_guest

import json
from pathlib import Path

PROFILES = json.loads((Path(__file__).with_name('device-profiles.json')).read_text())['profiles']
def profile_devices(profiles, eligibility):
    """Profiles by name where eligibility (a profile key, or a test on the profile) holds."""
    keep = eligibility if callable(eligibility) else lambda p: p[eligibility]
    return {
        p['name']: dict(p, nor=p['nor_bytes'], nand=p['raw_nand_bytes'],
                       input_height=p['height'] + p['silkscreen_height'])
        for p in profiles if keep(p)
    }


def runner_devices(profiles):
    return profile_devices(profiles, 'runner_eligible')


def frontend_devices(profiles):
    return profile_devices(profiles, 'available')


DEVICES = runner_devices(PROFILES)
FRONTEND_DEVICES = frontend_devices(PROFILES)
# DragonBall devices, run by frond-68k.
DEVICES_68K = profile_devices(PROFILES, 'runs_68k')
# EPOC devices (the Psion Revo): run by frond from their ROM image, but not Palm OS runner devices.
DEVICES_EPOC = profile_devices(PROFILES, lambda p: p['os'] == 'epoc' and p['device_type'] >= 0)
DEVICES_HPLX = profile_devices(PROFILES, lambda p: p['name'] == 'hp-360lx')
# Windows Mobile and Zaurus Linux devices run by frond from their own firmware.
DEVICES_OTHER_ARM = profile_devices(PROFILES, lambda p: p['name'] == 'hp-ipaq-rx1950' or
                                  p['name'] == 'microsoft-device-emulator' or p['name'].startswith('sharp-zaurus-'))
ROM_DEVICES = {**DEVICES, **DEVICES_68K, **DEVICES_EPOC, **DEVICES_HPLX, **DEVICES_OTHER_ARM}


def rom_device(device):
    """Look up the ROM profile, including temporary fixtures added to DEVICES."""
    for profiles in (DEVICES, DEVICES_68K, DEVICES_EPOC, DEVICES_HPLX, DEVICES_OTHER_ARM):
        if device in profiles:
            return profiles[device]
    raise KeyError(device)


def palm_images():
    """The private firmware folder (the deviceimages/palm layout) from FROND_DEVICE_IMAGES, else a path that isn't there."""
    return Path(os.environ.get('FROND_DEVICE_IMAGES') or '/nonexistent/set-FROND_DEVICE_IMAGES')


CORE = Path(__file__).resolve().parents[1] / 'out/frond'
CORE_68K = Path(__file__).resolve().parents[1] / 'out/frond-68k'


def core_for(device):
    """The runner binary for a device name."""
    return CORE_68K if device in DEVICES_68K else CORE


def session_file(path):
    """The .frond inside a saved machine folder, or a lone session file."""
    path = Path(path)
    if path.is_dir():
        found = [path / (path.name + '.frond'), path / 'session.frond', *sorted(path.glob('*.frond'))]
        return next((p for p in found if p.is_file()), path / (path.name + '.frond'))
    return path


class Core:
    """A core process driven over its console; waits on its output and frames, not on the clock."""

    def __init__(self, image, log, *args):
        self.lines, self.log = [], log.open('w')
        image = list(image)
        # A selected 68k device runs in frond-68k; heavy only where it's installed.
        device = image[image.index('--device') + 1] if '--device' in image[:-1] else None
        runner = ['heavy', 'emulator'] if shutil.which('heavy') else []
        self.process = subprocess.Popen([*runner, str(core_for(device)), *map(str, image), '--no-sound', *map(str, args)],
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        text=True, errors='replace', start_new_session=True,
                                        env={**os.environ, 'SDL_VIDEODRIVER': 'dummy', 'SDL_AUDIODRIVER': 'dummy'})
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()
        self.snaps = 0

    def read(self):
        for line in self.process.stdout:
            self.lines.append(line)
            self.log.write(line)

    def send(self, command, expect=None, timeout=30):
        """Sends a console command; with expect, returns the first later line holding one of its strings."""
        mark = len(self.lines)
        self.process.stdin.write(command + '\n')
        self.process.stdin.flush()
        if expect is None:
            return None
        expect = (expect,) if isinstance(expect, str) else expect
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            for line in self.lines[mark:]:
                if any(e in line for e in expect):
                    return line
            if self.process.poll() is not None:
                break
            time.sleep(0.1)
        raise AssertionError(f'no {expect} after {command}')

    def until(self, command, expect, done='', timeout=60):
        """Repeats a command until its reply holds done, e.g. while Palm OS isn't ready for host calls."""
        end = time.monotonic() + timeout
        while True:
            line = self.send(command, expect)
            if done in line:
                return line
            if time.monotonic() > end:
                raise AssertionError(f'{command}: no {done!r} after {timeout} s; last reply {line.strip()!r}')
            time.sleep(1)

    def launch(self, name, timeout=60):
        """Launches an app by database name, retrying while Palm OS isn't at a point that takes host calls."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            mark = len(self.lines)
            self.send(f'launch "{name}"')
            time.sleep(3)
            if not any('launch' in line and ('could not' in line or 'failed' in line) for line in self.lines[mark:]):
                return
        raise AssertionError(f'{name} did not launch')

    def replay(self, root, lines):
        self.snaps += 1
        path = root / f'console-{self.snaps}.replay'
        path.write_text('\n'.join(lines) + '\n')
        return self.send(f'input-replay "{path}"', 'input replay loaded')

    # A new replay replaces the running one, so these wait for their release to go out.
    def released(self, mark, timeout=10):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if any('replay event 2 ' in line for line in self.lines[mark:]):
                return
            time.sleep(0.05)
        raise AssertionError('replay release not sent')

    def key(self, root, name, hold_ms=200, timeout=10):
        mark = len(self.lines)
        self.replay(root, [f'0 key-down {name}', f'{hold_ms} key-up {name}'])
        self.released(mark, timeout)

    def tap(self, root, x, y, hold_ms=150, timeout=10):
        mark = len(self.lines)
        self.replay(root, [f'0 pen-down {x} {y}', f'{hold_ms} pen-up'])
        self.released(mark, timeout)

    def frame(self, path, timeout=10):
        """Saves a frame and returns its rows, or None with the LCD off."""
        path.unlink(missing_ok=True)
        mark = len(self.lines)
        self.replay(path.parent, [f'0 snapshot "{path}"'])
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if any('lcd-off' in line for line in self.lines[mark:]):
                return None
            if path.is_file():
                time.sleep(0.2)
                return png_rows(path)
            time.sleep(0.1)
        raise AssertionError('no frame')

    def wait_frame(self, path, check, timeout=60):
        """Polls frames until check(rows) holds; rows is None while the LCD is off."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            rows = self.frame(path)
            if check(rows):
                return rows
            time.sleep(1)
        raise AssertionError(f'{path.name}: frame never matched')

    def output(self):
        return ''.join(self.lines)

    def close(self, timeout=30):
        try:
            if self.process.poll() is None:
                self.process.stdin.write('quit\n')
                self.process.stdin.flush()
                self.process.wait(timeout=timeout)
        except (BrokenPipeError, subprocess.TimeoutExpired):
            pass
        finally:
            stop_guest(self.process)
        self.reader.join(timeout=5)
        self.process.stdin.close()
        self.process.stdout.close()
        self.log.close()
        return self.process.returncode


def png_rows(path):
    """Unfiltered rows of an 8-bit RGBA, non-interlaced PNG."""
    data, at, idat = path.read_bytes(), 8, b''
    while at < len(data):
        length, kind = struct.unpack('>I4s', data[at:at + 8])
        if kind == b'IHDR':
            width, height = struct.unpack('>II', data[at + 8:at + 16])
        elif kind == b'IDAT':
            idat += data[at + 8:at + 8 + length]
        at += 12 + length
    raw, stride, rows, prev = zlib.decompress(idat), width * 4, [], bytearray(width * 4)
    for y in range(height):
        kind, row = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = row[i - 4] if i >= 4 else 0
            b, c = prev[i], prev[i - 4] if i >= 4 else 0
            if kind == 1:
                row[i] = (row[i] + a) & 255
            elif kind == 2:
                row[i] = (row[i] + b) & 255
            elif kind == 3:
                row[i] = (row[i] + (a + b) // 2) & 255
            elif kind == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(bytes(row))
        prev = row
    return rows


def date_time_prefs(rows):
    """Prefs > Date & Time: the long blue Preferences tab, the panel title and a white body."""
    def px(x, y):
        return rows[y][4 * x:4 * x + 3]
    tab = sum(1 for x in range(100, 128) if px(x, 12)[2] > 150 and px(x, 12)[0] < 80)
    title = sum(1 for x in range(200, 316) for y in range(6, 20) if sum(px(x, y)) < 200)
    white = sum(1 for x in range(0, 320, 4) for y in range(150, 280, 4) if min(px(x, y)) > 230)
    return tab >= 8 and 400 <= title <= 600 and white > 0.9 * 80 * 33


def launcher_wallpaper(rows, top=150):
    """A large part of the launcher is coloured wallpaper."""
    return rows is not None and sum(
        1 for x in range(0, 320, 8) for y in range(top, 280, 8)
        if max(rows[y][4 * x:4 * x + 3]) - min(rows[y][4 * x:4 * x + 3]) > 30) > 400


def stock_launcher(rows):
    """The stock E2 launcher: blue separator, category selector and a coloured icon grid."""
    if rows is None or len(rows) < 320:
        return False
    blue = sum(1 for x in range(0, 312) if rows[26][4*x+2] > 150 and
               rows[26][4*x+2] - rows[26][4*x] > 50)
    category = sum(1 for y in range(6, 20) for x in range(296, 316)
                   if sum(rows[y][4*x:4*x+3]) < 200)
    cells = sum(1 for left in (16, 120, 220) for top in (40, 110, 182, 254)
                if sum(1 for y in range(top, top+40, 2) for x in range(left, left+70, 2)
                       if max(rows[y][4*x:4*x+3]) - min(rows[y][4*x:4*x+3]) > 50) > 30)
    return blue > 280 and category > 10 and cells >= 8


def upper_wallpaper_launcher(rows):
    return launcher_wallpaper(rows, 40) or stock_launcher(rows)


def calibration_target(rows, x, y):
    # The target's red rings around its centre.
    return rows is not None and sum(1 for dx in range(-12, 13, 3) for dy in range(-12, 13, 3)
        if 0 <= x + dx < 320 and 0 <= y + dy < 320 and rows[y + dy][4 * (x + dx)] > 180
        and rows[y + dy][4 * (x + dx) + 1] < 80) > 10


def factory_setup(core, root, taps, launcher, calibration=((291, 292), (27, 27), (160, 160))):
    """Calibrate and finish the measured factory forms, waiting for each screen. calibration is
    where to tap each of the three targets."""
    frame = root / 'boot-frame.png'
    for (x, y), tap in zip([(291, 292), (27, 27), (160, 160)], calibration):
        rows = core.wait_frame(frame, lambda rows: calibration_target(rows, x, y), 120)
        if x == 291:
            (root / 'calibrate.png').write_bytes(frame.read_bytes())
        core.tap(root, *tap)
    title = rows[:24]
    for step, (x, y) in enumerate(taps):
        seen = []

        def settled(rows):
            seen.append(None if rows is None else rows[:24])
            # A title bar, not a blank screen between forms.
            inked = rows is not None and sum(1 for row in rows[:24] for i in range(0, 1280, 16) if row[i] < 128) > 20
            body = rows is not None and any(min(rows[y][4 * x:4 * x + 3]) > 230
                                            for x in range(0, 320, 16) for y in range(80, 280, 16))
            return inked and body and rows[:24] != title and len(seen) > 1 and seen[-1] == seen[-2]
        rows = core.wait_frame(frame, settled, 30)
        (root / f'setup-{step}.png').write_bytes(frame.read_bytes())
        title = rows[:24]
        core.tap(root, x, y)
    core.wait_frame(root / 'launcher.png', launcher, 60)


def zire_setup(core, root):
    # Language OK, Welcome Next, Location Next, Not now, Done. The Zire calibrates in standard
    # pixels, so the corner taps sit inside the standard pixel it takes for each target's centre
    # (x 292-293 and y 292-293, x and y 28-29); then every later tap lands where it is made.
    factory_setup(core, root, [(40, 300), (280, 304), (280, 304), (45, 302), (35, 304)], launcher_wallpaper,
                  ((293, 292), (28, 28), (160, 160)))


def zire31_launcher(rows):
    if rows is None or len(rows) != 160:
        return False
    # Purple divider below the category menu, with coloured wallpaper below the icons.
    divider = sum(1 for r, g, b in zip(rows[13][::4], rows[13][1::4], rows[13][2::4])
                  if b > r + 28 and g < r)
    wallpaper = sum(1 for y in range(90, 160, 4) for x in range(0, 160, 4)
                    if max(rows[y][4*x:4*x+3]) - min(rows[y][4*x:4*x+3]) > 15)
    return divider > 140 and wallpaper > 450


def zire31_setup(core, root):
    def title(rows, left, right, light=False):
        if rows is None or len(rows) != 160:
            return False
        r, g, b = rows[2][600:603]
        bar = r == 156 if light else r == 99
        ink = sum(1 for y in range(2, 15) for x in range(left, right)
                  if (max(rows[y][4*x:4*x+3]) < 40 if light else min(rows[y][4*x:4*x+3]) > 230))
        return bar and b > g + 40 and ink > 20

    def target(rows, x, y):
        return rows is not None and sum(
            1 for dx in range(-5, 6) for dy in range(-5, 6)
            if rows[y + dy][4 * (x + dx)] > 180 and rows[y + dy][4 * (x + dx) + 1] < 80) > 25

    frame = root / 'boot-frame.png'
    core.wait_frame(frame, lambda rows: title(rows, 0, 50), 120)
    core.tap(root, 139, 151)
    for x, y in ((146, 146), (14, 14), (80, 80)):
        core.wait_frame(frame, lambda rows: target(rows, x, y), 30)
        if x == 146:
            (root / 'calibrate.png').write_bytes(frame.read_bytes())
        core.tap(root, x, y)
    # Set Location and Time, Configuration Completed, Install the CD.
    for left, right, x in ((75, 116, 139), (116, 148, 22), (0, 55, 19)):
        def form(rows):
            if not title(rows, left, right, light=True):
                return False
            # The Setup wizard draws the CD in the lower half of its last form.
            cd = rows[125][4 * 65:4 * 65 + 3]
            return (min(cd) < 210) == (left == 0)
        core.wait_frame(frame, form, 30)
        core.tap(root, x, 151)
    core.wait_frame(root / 'launcher.png', zire31_launcher, 60)


def z22_launcher(rows):
    if rows is None or len(rows) != 160:
        return False
    # The Launcher has a blue divider and pale blue wallpaper below the app grid.
    divider = sum(1 for x in range(160) if rows[13][4*x:4*x+3] == bytes((0, 102, 204)))
    wallpaper = sum(1 for y in range(68, 158, 3) for x in range(0, 160, 3)
                    for r, g, b in [rows[y][4*x:4*x+3]] if r >= 175 and b > r + 18 and b > g + 10)
    return divider > 140 and wallpaper > 1100


Z22_CALIBRATION = ((146, 146), (12, 12), (81, 80))


def z22_target(rows, x, y):
    return rows is not None and len(rows) == 160 and sum(
        1 for dx in range(-6, 7) for dy in range(-6, 7)
        if rows[y + dy][4 * (x + dx)] >= 170 and
        max(rows[y + dy][4 * (x + dx) + 1:4 * (x + dx) + 3]) < 60) > 35


def z22_factory_setup(core, root, frame):
    def pixel(rows, x, y, colour):
        return rows is not None and len(rows) == 160 and rows[y][4*x:4*x+3] == bytes(colour)

    def title_ink(rows, left, right):
        return sum(1 for y in range(2, 14) for x in range(left, right)
                   if max(rows[y][4*x:4*x+3]) < 50)

    blue, grey = (0, 102, 204), (221, 221, 221)
    welcome, form = (102, 102, 153), (153, 153, 204)
    for x, y in Z22_CALIBRATION:
        core.wait_frame(frame, lambda rows: z22_target(rows, x, y), 45)
        core.tap(root, x, y)
    core.wait_frame(frame, lambda rows: pixel(rows, 7, 16, grey) and pixel(rows, 2, 135, (85, 85, 85)), 45)
    core.tap(root, 29, 18)
    core.wait_frame(frame, lambda rows: pixel(rows, 7, 16, blue) and pixel(rows, 136, 152, grey), 30)
    core.tap(root, 142, 152)

    # Confirming the language reboots and loads the stock content. This can take a few minutes on Exact.
    rows = core.wait_frame(frame, lambda rows: pixel(rows, 153, 8, welcome) and
                           (pixel(rows, 8, 82, blue) or pixel(rows, 132, 149, grey)), 360)
    if pixel(rows, 8, 82, blue):
        core.tap(root, 21, 147)
        core.wait_frame(frame, lambda rows: pixel(rows, 153, 8, welcome) and pixel(rows, 132, 149, grey), 30)
    core.tap(root, 143, 152)
    # Set Location and Time, Configuration Completed, then Install the CD.
    core.wait_frame(frame, lambda rows: pixel(rows, 153, 8, form) and title_ink(rows, 66, 103) > 80
                    and title_ink(rows, 115, 142) < 15, 30)
    core.tap(root, 143, 152)
    core.wait_frame(frame, lambda rows: pixel(rows, 153, 8, form) and title_ink(rows, 115, 142) > 35, 30)
    core.tap(root, 22, 152)
    core.wait_frame(frame, lambda rows: pixel(rows, 153, 8, form) and pixel(rows, 70, 126, welcome), 30)
    core.tap(root, 19, 152)
    core.wait_frame(root / 'launcher.png', z22_launcher, 60)


def z22_setup(core, root):
    def preferences(rows):
        return rows is not None and len(rows) == 160 and rows[13][400:403] == bytes((0, 102, 204)) and (
            rows[34][24:27] == bytes((0, 102, 204)) or rows[150][64:67] == bytes((221, 221, 221)))

    frame = root / 'boot-frame.png'
    rows = core.wait_frame(frame, lambda rows: z22_launcher(rows) or preferences(rows) or
                           z22_target(rows, *Z22_CALIBRATION[0]), 300)
    if z22_target(rows, *Z22_CALIBRATION[0]):
        z22_factory_setup(core, root, frame)
        return
    if z22_launcher(rows):
        return
    # Date & Time opens as a Preferences form. Done returns to the Preferences list.
    if rows[150][64:67] == bytes((221, 221, 221)):
        core.tap(root, 19, 151)
        rows = core.wait_frame(frame, lambda rows: z22_launcher(rows) or
                              (preferences(rows) and rows[34][24:27] == bytes((0, 102, 204))), 60)
    if not z22_launcher(rows):
        core.tap(root, 12, 175)
    core.wait_frame(root / 'launcher.png', z22_launcher, 60)


def zire_reminder(rows):
    """The Zire's setup Reminder: a full-width blue title bar, a white body and OK, Snooze and Go To buttons.

    Setup sets it as a one-time alarm an hour after Done; OK at (50, 280) clears it with no further alarm."""
    if rows is None or len(rows) != 320:
        return False
    def px(x, y):
        return tuple(rows[y][4 * x:4 * x + 3])
    title = sum(1 for x in range(320) if px(x, 26) == (0, 101, 206))
    white = sum(1 for x in range(0, 320, 4) for y in range(40, 250, 4) if min(px(x, y)) > 230)
    # The left and right outlines of the three buttons on y = 280, and the OK button's top and bottom.
    outline = [sum(px(x, 280)) < 300 for x in (12, 104, 114, 238)] + [sum(px(60, y)) < 300 for y in (256, 306)]
    return title == 320 and white > 0.7 * 80 * 53 and all(outline)


def zire31_reminder(rows):
    """The Zire 31's setup Reminder (160x160): a full-width blue title bar and border, a white body and OK, Snooze
    and Go To buttons. Setup sets it as a one-time alarm an hour after Done; OK at (29, 140) clears it."""
    if rows is None or len(rows) != 160 or len(rows[0]) != 160 * 4:
        return False
    def px(x, y):
        return tuple(rows[y][4 * x:4 * x + 3])
    title = sum(1 for x in range(160) if px(x, 2) == (49, 0, 156))
    white = sum(1 for x in range(4, 156, 2) for y in range(20, 120, 2) if min(px(x, y)) > 230)
    # The left and right outlines of OK and Snooze on y = 140, and the OK button's top and bottom.
    outline = [sum(px(x, 140)) < 300 for x in (6, 52, 57, 102)] + [sum(px(29, y)) < 300 for y in (128, 153)]
    return title == 160 and white > 0.7 * 76 * 50 and all(outline)


def e2_setup(core, root):
    """Finish factory setup on blank NAND, or Date & Time on configured NAND."""
    rows = core.wait_frame(root / 'boot-frame.png', lambda rows: calibration_target(rows, 291, 292) or
                           (rows is not None and date_time_prefs(rows)), 120)
    if calibration_target(rows, 291, 292):
        # Welcome Next, Location Next, Not now, Done.
        return factory_setup(core, root, [(280, 304), (280, 304), (45, 304), (35, 304)],
                             upper_wallpaper_launcher)
    core.tap(root, 35, 305)
    core.tap(root, 27, 352)
    core.wait_frame(root / 'launcher.png', lambda rows: launcher_wallpaper(rows, 40), 60)


def e2_denvfs_target(rows, x, y):
    """The de-NVFS Digitizer's four black triangles, with white gaps between them."""
    if rows is None or len(rows) != 320:
        return False
    def dark(dx, dy):
        return max(rows[y+dy][4*(x+dx):4*(x+dx)+3]) < 80
    return (all(dark(dx, dy) for dx in (-10, 10) for dy in (-10, 10)) and
            not dark(0, -10) and not dark(-10, 0))


def e2_denvfs_prefs(rows):
    return (rows is not None and len(rows) == 320 and
            sum(tuple(rows[12][4*x:4*x+3]) == (49, 0, 156) for x in range(10, 130)) >= 50 and
            sum(max(rows[60][4*x:4*x+3]) < 180 for x in range(310)) >= 300)


def e2_denvfs_launcher(rows):
    """The purple status strip, category selector and coloured four-row icon grid."""
    if rows is None or len(rows) != 320:
        return False
    purple = sum(tuple(rows[26][4*x:4*x+3]) == (49, 0, 156) for x in range(312))
    category = sum(max(rows[y][4*x:4*x+3]) < 80 for y in range(6, 20) for x in range(272, 316))
    cells = sum(sum(max(rows[y][4*x:4*x+3]) - min(rows[y][4*x:4*x+3]) > 50
                    for y in range(top, top+40, 2) for x in range(left, left+70, 2)) > 30
                for left in (16, 120, 220) for top in (40, 110, 182, 254))
    return purple > 280 and category > 10 and cells >= 8


def e2_denvfs_setup(core, root):
    """Calibrate the RAM-backed E2 firmware, then leave Preferences with physical Home."""
    frame = root / 'boot-frame.png'
    rows = core.wait_frame(frame, lambda rows: e2_denvfs_target(rows, 20, 20) or
                           e2_denvfs_prefs(rows) or e2_denvfs_launcher(rows) or
                           (rows is not None and len(rows) == 320 and date_time_prefs(rows)), 120)
    if e2_denvfs_launcher(rows):
        return
    if e2_denvfs_target(rows, 20, 20):
        for number, (x, y) in enumerate(((20, 20), (300, 300), (160, 120))):
            core.wait_frame(frame, lambda rows: e2_denvfs_target(rows, x, y), 30)
            (root / f'calibrate-{number}.png').write_bytes(frame.read_bytes())
            core.tap(root, x, y)
        core.wait_frame(root / 'preferences.png', e2_denvfs_prefs, 30)
    core.tap(root, 27, 352)
    core.wait_frame(root / 'launcher.png', e2_denvfs_launcher, 60)


def e3_launcher(rows):
    """The E3's stock launcher above its guest-drawn input area and status bar."""
    return rows is not None and len(rows) == 480 and stock_launcher(rows)


def e3_digitizer_done(rows):
    if rows is None or len(rows) != 480:
        return False
    # Success text, the Done outline and the blue input area's left and right panels.
    ink = sum(max(rows[y][4*x:4*x+3]) < 80 for y in range(42, 60) for x in range(5, 120))
    return (ink > 180 and max(rows[292][4*35:4*35+3]) < 80 and
            all(rows[340][4*x+2] > 140 and rows[340][4*x] < 140 for x in (3, 315)))


def e3_setup(core, root):
    """Calibrate the E3, finish Digitizer, then use its virtual Applications button."""
    frame = root / 'boot-frame.png'
    rows = core.wait_frame(frame, lambda rows: calibration_target(rows, 291, 292) or
                           e3_launcher(rows) or (rows is not None and len(rows) == 480 and date_time_prefs(rows)), 120)
    if e3_launcher(rows):
        return
    if calibration_target(rows, 291, 292):
        for number, (x, y) in enumerate(((291, 292), (27, 27), (160, 160))):
            core.wait_frame(frame, lambda rows: calibration_target(rows, x, y), 30)
            (root / f'calibrate-{number}.png').write_bytes(frame.read_bytes())
            core.tap(root, x, y)
        core.wait_frame(root / 'digitizer-done.png', e3_digitizer_done, 30)
    core.tap(root, 35, 305)
    core.tap(root, 32, 352)
    core.wait_frame(root / 'launcher.png', e3_launcher, 60)


def tx_setup(core, root):
    """Finish the TX's Date & Time form, then open the launcher with the Home key."""
    def prefs(rows):
        # The blue Preferences tab at the top left, the Date & Time title and a white form body.
        if rows is None:
            return False
        title = sum(1 for x in range(200, 316) for y in range(6, 20) if sum(rows[y][4 * x:4 * x + 3]) < 200)
        blue = sum(1 for x in range(10, 120) if rows[12][4 * x + 2] > 150 and rows[12][4 * x] < 80)
        white = sum(1 for x in range(0, 320, 4) for y in range(100, 180, 4) if min(rows[y][4 * x:4 * x + 3]) > 230)
        return 400 <= title <= 600 and blue >= 40 and white > 0.7 * 80 * 20
    core.wait_frame(root / 'boot-frame.png', prefs, 120)
    core.tap(root, 35, 305)
    core.wait_frame(root / 'setup-frame.png', lambda rows: rows is not None and not prefs(rows), 30)
    time.sleep(2)
    core.key(root, 'home')
    core.wait_frame(root / 'launcher.png', launcher_wallpaper, 60)


def tg50_setup_step(rows, step):
    if rows is None or len(rows) != 320:
        return False
    red, green, blue = rows[3][12:15]
    if not (red < 100 and green < 50 and blue > 100):
        return False
    white = lambda x, y: min(rows[y][4*x:4*x+3]) > 230
    if step == 1:
        return white(89, 10) and not white(90, 8)
    if step == 2:
        return white(90, 8) and white(90, 17)
    if step == 3:
        return white(90, 8) and not white(90, 17)
    return step == 4 and not white(89, 10) and white(94, 17)


def tg50_calibration_target(rows, x, y):
    if rows is None or len(rows) != 320 or min(rows[0][1276:1279]) < 230:
        return False
    return sum(1 for yy in range(y-14, y+15) for xx in range(x-14, x+15)
               if max(rows[yy][4*xx:4*xx+3]) < 80) > 280


def tg50_launcher(rows):
    if rows is None or len(rows) != 320:
        return False
    # The grey Sony sidebar, lower CLIÉ lettering and selected blue application row.
    sidebar = sum(1 for y in range(175, 318, 4) for x in range(2, 104, 4)
                  if 160 < min(rows[y][4*x:4*x+3]) and max(rows[y][4*x:4*x+3]) < 230)
    lettering = sum(1 for y in range(295, 313) for x in range(12, 90)
                    if max(rows[y][4*x:4*x+3]) < 130)
    selected = sum(1 for y in range(80, 120, 4) for x in range(124, 310, 4)
                   if rows[y][4*x+2] > 140 and rows[y][4*x] < 100)
    return sidebar > 500 and lettering > 70 and selected > 250


def tg50_setup(core, root):
    frame = root / 'boot-frame.png'
    rows = core.wait_frame(frame, lambda rows: tg50_setup_step(rows, 1) or tg50_launcher(rows), 120)
    if tg50_launcher(rows):
        return
    (root / 'setup-1.png').write_bytes(frame.read_bytes())
    core.tap(root, 160, 150)
    core.wait_frame(frame, lambda rows: tg50_setup_step(rows, 2), 30)
    (root / 'setup-2.png').write_bytes(frame.read_bytes())
    core.tap(root, 160, 150)
    for number, (x, y) in enumerate(((20, 20), (300, 300), (160, 120))):
        core.wait_frame(frame, lambda rows: tg50_calibration_target(rows, x, y), 30)
        (root / f'calibrate-{number}.png').write_bytes(frame.read_bytes())
        core.tap(root, x, y)
    core.wait_frame(frame, lambda rows: tg50_setup_step(rows, 3), 30)
    (root / 'setup-3.png').write_bytes(frame.read_bytes())
    core.tap(root, 135, 306)
    core.wait_frame(frame, lambda rows: tg50_setup_step(rows, 4), 30)
    (root / 'setup-4.png').write_bytes(frame.read_bytes())
    core.tap(root, 219, 306)
    core.wait_frame(root / 'launcher.png', tg50_launcher, 60)


def iiix_dark(rows, x, y):
    return sum(rows[y][4 * x:4 * x + 3]) < 250


def iiix_target(rows, x, y):
    """The IIIx calibration cross centred on (x, y): four arrow tips 10 pixels out, a dot in the middle."""
    if rows is None or len(rows) != 160 or not (10 <= x < 150 and 10 <= y < 150):
        return False
    tips = all(iiix_dark(rows, x + dx, y + dy) for dx in (-10, 10) for dy in (-10, 10))
    gaps = not any(iiix_dark(rows, x + dx, y + dy) for dx, dy in ((0, -5), (0, 5), (-5, 0), (5, 0)))
    ink = sum(iiix_dark(rows, xx, yy) for yy in range(y - 10, y + 11) for xx in range(x - 10, x + 11))
    return tips and gaps and iiix_dark(rows, x, y) and 120 <= ink <= 220


def iiix_title(rows):
    """An inverted title tab at the top left over a full-width line, as on every IIIx form."""
    return (rows is not None and len(rows) == 160 and
            sum(iiix_dark(rows, x, y) for x in range(2, 30) for y in range(1, 11)) > 150 and
            sum(iiix_dark(rows, x, 13) for x in range(160)) > 150)


def iiix_buttons(rows):
    """Centres of the 10 to 15 pixel high buttons along the bottom of a form, left to right."""
    if rows is None or len(rows) != 160:
        return []
    for top in range(130, 150):
        spans, x = [], 0
        while x < 160:
            if iiix_dark(rows, x, top):
                start = x
                while x < 160 and iiix_dark(rows, x, top):
                    x += 1
                bottom = next((b for b in range(top + 9, min(top + 15, 160))
                               if all(iiix_dark(rows, xx, b) for xx in range(start, x))), None)
                # An outline, not a filled shape: light just inside the top edge.
                inside = range(start + 3, x - 3)
                if x - start >= 12 and bottom and sum(not iiix_dark(rows, xx, top + 2) for xx in inside) > 0.8 * len(inside):
                    spans.append(((start + x) // 2, (top + bottom) // 2))
            x += 1
        if spans:
            return spans
    return []


def iiix_launcher(rows):
    """The launcher: a title tab, the category trigger at the top right and a grid of app icons."""
    if not iiix_title(rows):
        return False
    trigger = any(all(iiix_dark(rows, x + i, y + i) and iiix_dark(rows, x + 7 - i, y + i) and
                      not iiix_dark(rows, x + i - 1, y + i) for i in range(4))
                  for y in range(2, 8) for x in range(100, 150))
    # Three columns of icons, rows about 35 pixels apart.
    icons = sum(1 for top in (20, 55, 90) for cx in (24, 76, 128)
                if sum(iiix_dark(rows, x, y) for x in range(cx - 10, cx + 10) for y in range(top, top + 18)) > 25)
    return trigger and icons >= 7


def iiix_changed(core, frame, before):
    """The next frame that differs from before and then holds still."""
    seen = []

    def settled(rows):
        seen.append(rows)
        return rows is not None and rows != before and len(seen) > 1 and seen[-1] == seen[-2]
    return core.wait_frame(frame, settled, 30)


IIIX_CALIBRATION = ((10, 10), (149, 149), (79, 60))


def iiix_calibrate(core, root, frame, first_timeout=30, target=iiix_target, points=IIIX_CALIBRATION):
    for number, (x, y) in enumerate(points):
        core.wait_frame(frame, lambda rows: target(rows, x, y), first_timeout if number == 0 else 30)
        (root / f'calibrate-{number}.png').write_bytes(frame.read_bytes())
        core.tap(root, x, y)


def iiix_setup_pages(core, root, frame):
    """The two setup pages (Country, time and date), then Done, and the launcher."""
    for step, count in ((3, 2), (4, 3)):
        rows = core.wait_frame(frame, lambda rows: iiix_title(rows) and len(iiix_buttons(rows)) == count, 30)
        # Let the page finish drawing before measuring the buttons.
        time.sleep(1.5)
        rows = core.frame(frame)
        assert iiix_title(rows) and len(iiix_buttons(rows)) == count, f'setup page {step} changed while it drew'
        (root / f'setup-{step}.png').write_bytes(frame.read_bytes())
        # Next, then Done: the right-most button.
        core.tap(root, *iiix_buttons(rows)[-1])
    core.wait_frame(root / 'launcher.png', iiix_launcher, 60)


def iiix_setup(core, root):
    """Palm OS 3.1 to 4.1 setup: two tap-anywhere pages, three calibration targets, Next, then Done.
    The m105's ROM calibrates first, then asks for the language (English is chosen, OK, then Yes)."""
    frame = root / 'boot-frame.png'
    rows = core.wait_frame(frame, lambda rows: iiix_title(rows) or iiix_launcher(rows) or iiix_target(rows, 10, 10), 120)
    if iiix_launcher(rows):
        return
    if iiix_target(rows, 10, 10):
        iiix_calibrate(core, root, frame)
        rows = iiix_changed(core, frame, rows)
        (root / 'language.png').write_bytes(frame.read_bytes())
        core.tap(root, 14, 152)
        rows = iiix_changed(core, frame, rows)
        (root / 'language-confirm.png').write_bytes(frame.read_bytes())
        core.tap(root, 30, 146)
        iiix_changed(core, frame, rows)
        iiix_setup_pages(core, root, frame)
        return
    rows = core.wait_frame(frame, iiix_title, 30)
    for step in (1, 2):
        (root / f'setup-{step}.png').write_bytes(frame.read_bytes())
        core.tap(root, 80, 120)
        rows = iiix_changed(core, frame, rows)
    iiix_calibrate(core, root, frame)
    iiix_setup_pages(core, root, frame)


def iii_tab(rows):
    """Width of the inverted title tab at the top left. The launcher's tab (the clock) is short, a form's is long."""
    return next((x for x in range(160) if not iiix_dark(rows, x, 2)), 160)


def iii_prefs(rows):
    """The Preferences form OS 3.0 opens after the calibration: a title tab as wide as its name."""
    return iiix_title(rows) and iii_tab(rows) >= 62


def iii_launcher(rows):
    return iiix_launcher(rows) and iii_tab(rows) < 62


def iii_setup(core, root):
    """Palm III, OS 3.0: three calibration targets, then Preferences with no setup pages; the Applications
    silkscreen key opens the launcher."""
    frame = root / 'boot-frame.png'
    rows = core.wait_frame(frame, lambda rows: iii_launcher(rows) or iii_prefs(rows) or iiix_target(rows, 10, 10), 120)
    if iii_launcher(rows):
        return
    if not iiix_target(rows, 10, 10):
        return iiix_setup(core, root)
    if iiix_target(rows, 10, 10):
        iiix_calibrate(core, root, frame)
        core.wait_frame(frame, iii_prefs, 60)
    (root / 'preferences.png').write_bytes(frame.read_bytes())
    # Let the form finish drawing, then Applications (the Home key).
    time.sleep(3)
    core.tap(root, 13, 178)
    core.wait_frame(root / 'launcher.png', iii_launcher, 60)


def pilot_target(rows, x, y):
    """The OS 2.0 arrows or the dotted cross used by OS 1.0."""
    if iiix_target(rows, x, y):
        return True
    if rows is None or len(rows) != 160:
        return False
    return all(iiix_dark(rows, x + d, y) == (d % 2 == 0) and
               iiix_dark(rows, x, y + d) == (d % 2 == 0) for d in range(-8, 9))


def pilot_apps(rows, top):
    """The framed app grid ends at the battery and clock row on line 141."""
    if rows is None or len(rows) != 160:
        return False
    return (all(iiix_dark(rows, x, y) for y in (top, 141, 158) for x in range(4, 156)) and
            all(iiix_dark(rows, x, y) for x in (0, 159) for y in range(top + 2, 157)) and
            # The Welcome splash also has dark edges, but has no light strip below the clock.
            sum(not iiix_dark(rows, x, 155) for x in range(4, 156)) > 100)


def pilot_launcher(rows):
    """OS 1.0 draws Applications over the current app."""
    return pilot_apps(rows, 35)


def palmpilot_launcher(rows):
    """OS 2.0 opens a full-screen Applications grid."""
    return pilot_apps(rows, 1)


def pilot_form(rows):
    """A form's title bar has an end. The Welcome splash is dark across the screen."""
    return iiix_title(rows) and iii_tab(rows) < 160


def pilot_setup(core, root, launcher=pilot_launcher, points=((10, 10), (150, 150), (80, 60))):
    """Calibrate and open Applications from Preferences."""
    frame = root / 'boot-frame.png'
    first_target = lambda rows: pilot_target(rows, 10, 10)
    preferences = lambda rows: pilot_form(rows) and iii_prefs(rows)
    rows = core.wait_frame(frame, lambda rows: launcher(rows) or preferences(rows) or first_target(rows), 120)
    if launcher(rows):
        return
    if first_target(rows):
        iiix_calibrate(core, root, frame, target=pilot_target, points=points)
        core.wait_frame(frame, preferences, 60)
    (root / 'preferences.png').write_bytes(frame.read_bytes())
    core.tap(root, 13, 178)
    core.wait_frame(root / 'launcher.png', launcher, 60)


def palmpilot_setup(core, root):
    return pilot_setup(core, root, launcher=palmpilot_launcher, points=IIIX_CALIBRATION)


def halve(rows):
    """A 320x320 frame as 160x160, each pixel the darkest of its 2x2 block, so the IIIx checks see thin lines."""
    if rows is None or len(rows) != 320:
        return rows
    out = []
    for y in range(0, 320, 2):
        row = bytearray()
        for x in range(0, 320, 2):
            block = [rows[yy][4 * xx:4 * xx + 4] for yy in (y, y + 1) for xx in (x, x + 1)]
            row += min(block, key=lambda p: sum(p[:3]))
        out.append(bytes(row))
    return out


class HalfCore:
    """A 320x320 Palm (the m520, the CLIE T415) seen as a 160x160 one: frames halved, taps doubled."""

    def __init__(self, core):
        self.core = core

    def __getattr__(self, name):
        return getattr(self.core, name)

    def frame(self, path, timeout=10):
        return halve(self.core.frame(path) if timeout == 10 else self.core.frame(path, timeout))

    def wait_frame(self, path, check, timeout=60):
        return halve(self.core.wait_frame(path, lambda rows: check(halve(rows)), timeout))

    def tap(self, root, x, y, hold_ms=150):
        return self.core.tap(root, 2 * x + 1, 2 * y + 1, hold_ms)


def iiix_hires_setup(core, root):
    """The IIIx setup on a 320x320 LCD."""
    return iiix_setup(HalfCore(core), root)


def classic_target(rows, x, y):
    """A calibration cross as iiix_target sees it, with text allowed beside it (the m105's first page)."""
    if rows is None or len(rows) != 160:
        return False
    tips = all(iiix_dark(rows, x + dx, y + dy) for dx in (-10, 10) for dy in (-10, 10))
    gaps = not any(iiix_dark(rows, x + dx, y + dy) for dx, dy in ((0, -5), (0, 5), (-5, 0), (5, 0)))
    return tips and gaps and iiix_dark(rows, x, y)


def classic_setup(core, root, tries=40):
    """First boot of a 68k Palm whatever its ROM shows: calibration targets, tap-anywhere pages, language
    (its one button, then the first button of the confirmation), Next and Done pages, Preferences left through Applications.
    Each frame is read for what it shows, so the order of the pages doesn't matter."""
    frame = root / 'boot-frame.png'
    shown, confirm = None, False
    for count in range(tries):
        rows = core.wait_frame(frame, lambda rows: rows is not None and len(rows) == 160, 120)
        time.sleep(1.5)
        rows = core.frame(frame)
        if rows is None or len(rows) != 160:
            continue
        if iiix_launcher(rows) or iii_launcher(rows):
            return rows
        point = next(((x, y) for x, y in IIIX_CALIBRATION if classic_target(rows, x, y)), None)
        buttons = iiix_buttons(rows)
        if point:
            action = point
            (root / f'step-{count}-target.png').write_bytes(frame.read_bytes())
        elif iii_prefs(rows) and not buttons:
            action = (13, 178)
        elif buttons:
            # A language page or its confirmation has its OK or Yes at the left; Next and Done are at the right.
            if len(buttons) == 1 or confirm:
                action = buttons[0]
            else:
                action = buttons[-1]
            confirm = len(buttons) == 1
        elif iiix_title(rows):
            action = (80, 120)
        else:
            time.sleep(2)
            continue
        (root / f'step-{count}.png').write_bytes(frame.read_bytes())
        core.tap(root, *action)
        # The next page replaces this one: wait for a different, still frame.
        end = time.monotonic() + 20
        while time.monotonic() < end:
            time.sleep(1)
            now = core.frame(frame)
            if now is not None and now != rows:
                break
        else:
            if shown == action:
                raise AssertionError(f'classic setup: {action} did not change the page')
        shown = action
    raise AssertionError('classic setup: no launcher')


def classic_hires_setup(core, root):
    """classic_setup on a 320x320 LCD."""
    return classic_setup(HalfCore(core), root)


def iiix_hires_launcher(rows):
    return iiix_launcher(halve(rows))


def dana_geometry(rows):
    return rows is not None and len(rows) == 160 and all(len(row) == 560 * 4 for row in rows)


def dana_setup_title(rows):
    return dana_geometry(rows) and iiix_title([row[800:1440] for row in rows])


def dana_launcher(rows):
    if not dana_geometry(rows):
        return False
    # Full-width title separator and two rows of icons, outside compatibility mode.
    return (sum(iiix_dark(rows, x, 13) for x in range(560)) > 550 and
            sum(iiix_dark(rows, x, y) for x in range(15, 190) for y in range(20, 80)) > 900 and
            sum(iiix_dark(rows, x, y) for x in range(375, 510) for y in range(20, 80)) > 350)


def dana_erase(rows):
    return (dana_geometry(rows) and not dana_setup_title(rows) and not dana_launcher(rows) and
            250 < sum(iiix_dark(rows, x, y) for x in range(210, 355) for y in range(60, 95)) < 1100 and
            not any(iiix_dark(rows, x, y) for x in range(200) for y in range(160)))


def dana_setup(core, root):
    frame = root / 'boot-frame.png'
    rows = core.wait_frame(frame, lambda r: dana_setup_title(r) or dana_launcher(r), 120)
    if dana_launcher(rows):
        return
    # Measured Dana OS 4.1 compatibility-mode display coordinates.
    for x, y in ((280, 80), (280, 80), (10, 10), (550, 150), (280, 64), (267, 152), (309, 152)):
        before = rows
        core.tap(root, x, y)
        rows = core.wait_frame(frame, lambda r: dana_geometry(r) and r != before, 30)
    core.wait_frame(root / 'launcher.png', dana_launcher, 60)


def dana_reset(core, root, hard):
    core.send('reset-hard' if hard else 'reset', 'done', timeout=60)
    if hard:
        core.wait_frame(root / 'reset-erase.png', dana_erase, 120)
        # Release before reboot, where held Up selects the USB startup path.
        core.key(root, 'up', hold_ms=200)
        core.wait_frame(root / 'reset-setup.png', dana_setup_title, 120)
        dana_setup(core, root)
    else:
        rows = core.wait_frame(root / 'reset-launcher.png', lambda r: dana_launcher(r) or dana_setup_title(r), 120)
        if not dana_launcher(rows):
            core.tap(root, 393, 65)
            core.wait_frame(root / 'reset-launcher.png', dana_launcher, 60)


def revo_geometry(rows):
    return rows is not None and len(rows) == 160 and all(len(row) == 480 * 4 for row in rows)


def revo_desktop(rows, device):
    """The Revo's System screen: the Documents tab down the left, the toolbar on the right with its title.
    The ranges are the model's own ROM's (REVO_DESKTOPS)."""
    if not revo_geometry(rows):
        return False
    # Red of each pixel; the LCD shows greys.
    dark = lambda x, y: rows[y][4 * x] < 128
    toolbar = sum(dark(x, y) for x in range(424, 480) for y in range(160))
    tab = sum(dark(x, y) for x in range(0, 20) for y in range(160))
    title = sum(dark(x, y) for x in range(430, 480) for y in range(0, 18))
    ranges = REVO_DESKTOPS[device]
    return (ranges['tab'][0] <= tab <= ranges['tab'][1] and
            ranges['toolbar'][0] <= toolbar <= ranges['toolbar'][1] and
            ranges['title'][0] <= title <= ranges['title'][1])


# Dark pixel counts of the System screen's regions, measured from the 1.06 (390) English ROM's cold start.
REVO_DESKTOP = {'tab': (400, 550), 'toolbar': (1750, 2250), 'title': (220, 265)}
# The 618c's 1.08 (14) Chinese ROM: tab 353, toolbar 1666, title 157 at its cold start.
REVO_DESKTOPS = {'psion-revo': REVO_DESKTOP, 'psion-revo-plus': REVO_DESKTOP,
                 'psion-revo-618c': {'tab': (300, 400), 'toolbar': (1450, 1749), 'title': (130, 185)}}


def revo_setup(core, root, device):
    # A cold start shows the splash for about 28 s of guest time, then the System screen; no setup to tap through.
    core.wait_frame(root / 'boot-frame.png', functools.partial(revo_desktop, device=device), 240)


def five_mx_desktop(rows):
    """System or Desktop on the stock 640×240 5mx family ROMs."""
    if rows is None or len(rows) != 240 or any(len(row) != 640 * 4 for row in rows):
        return False

    def dark(left, right, bottom):
        return sum(pixel < 128 for row in rows[:bottom] for pixel in row[4 * left:4 * right:4])

    return (2550 <= dark(0, 20, 240) <= 2800 and
            3900 <= dark(572, 640, 240) <= 4500 and
            220 <= dark(575, 640, 18) <= 330)


def five_mx_setup(core, root):
    core.wait_frame(root / 'boot-frame.png', five_mx_desktop, 240)


def sibo_system(rows, *, settled=True):
    if not rows:
        return False
    width, height = len(rows[0]) // 4, len(rows)
    if (width, height) not in ((240, 80), (240, 100), (240, 160), (480, 160)):
        return False
    if any(len(row) != width * 4 for row in rows):
        return False

    def dark(top, bottom, left=1, right=width - 1):
        return sum(value < 128 for row in rows[top:bottom] for value in row[4 * left:4 * right:4])

    if height == 100:
        # Workabout waits on the startup SSD prompt, below the dotted background.
        return (900 < dark(40, 50) < 1200 and 280 < dark(71, 80) < 380 and
                200 < dark(81, 90) < 420 and 200 < dark(70, 73, 5, width - 5) < 260)
    if height == 80:
        # The early System desktop has six icons, a white gap and a logo at the foot.
        footer_clear = not settled or dark(70, 77, 2, 56) < 40
        return dark(3, 36) > 1300 and dark(40, 47) < 24 and dark(50, 75) > 350 and footer_clear
    # The larger desktop keeps the area below the app icons empty.
    # The footer can briefly say Updating lists. Leave it out when checking the selected app.
    bottom = 148 if settled else 138
    border = all(row[0] < 128 and row[(width - 1) * 4] < 128 for row in rows[85:bottom])
    return dark(15, 70) > width * 6 and dark(85, bottom) == 0 and border


def sibo_setup(core, root):
    core.wait_frame(root / 'boot-frame.png', sibo_system, 90)


def sibo_reset(core, root, hard):
    core.send('reset-hard' if hard else 'reset')
    core.wait_frame(root / 'reset-splash.png', lambda rows: not sibo_system(rows), 20)
    sibo_setup(core, root)


def series5_desktop(rows):
    # The original Series 5 has the same System tabs and toolbar as the 5mx.
    # The otherwise empty file pane also distinguishes System from the Control Panel.
    return five_mx_desktop(rows) and sum(
        value < 128 for row in rows[32:220] for value in row[4 * 320:4 * 564:4]) < 1000


def series5_setup(core, root):
    # Stock 145 goes straight from the splash to System.
    core.wait_frame(root / 'boot-frame.png', series5_desktop, 240)


def series5_reset(core, root, hard):
    core.send('reset-hard' if hard else 'reset')
    core.wait_frame(root / 'reset-splash.png', lambda rows: not series5_desktop(rows), 60)
    series5_setup(core, root)


def osaris_desktop(rows):
    if rows is None or len(rows) != 200 or any(len(row) != 320 * 4 for row in rows):
        return False

    def dark(left, top, right, bottom):
        return sum(pixel < 128 for row in rows[top:bottom] for pixel in row[4 * left:4 * right:4])

    # The drive tab and directory pane differ between the English and French cold starts.
    return dark(0, 0, 20, 200) > 1100 and dark(268, 0, 320, 200) > 1800 and 85 <= dark(267, 0, 320, 18) <= 210


def osaris_setup(core, root):
    core.wait_frame(root / 'boot-frame.png', osaris_desktop, 240)


def osaris_reset(core, root, hard):
    core.send('reset-hard' if hard else 'reset')
    core.wait_frame(root / 'reset-splash.png', lambda rows: not osaris_desktop(rows), 60)
    osaris_setup(core, root)


def geofox_desktop(rows):
    if rows is None or len(rows) != 320 or any(len(row) != 640 * 4 for row in rows):
        return False

    def dark(left, top, right, bottom):
        return sum(pixel < 128 for row in rows[top:bottom] for pixel in row[4 * left:4 * right:4])

    return (dark(0, 0, 24, 320) > 4400 and 2800 < dark(570, 23, 640, 180) < 3500 and
            190 < dark(571, 0, 639, 24) < 280)


def geofox_setup(core, root):
    core.wait_frame(root / 'boot-frame.png', geofox_desktop, 240)


def geofox_reset(core, root, hard):
    core.send('reset-hard' if hard else 'reset')
    core.wait_frame(root / 'reset-splash.png', lambda rows: not geofox_desktop(rows), 60)
    geofox_setup(core, root)


def hp360lx_geometry(rows):
    return rows is not None and len(rows) == 240 and all(len(row) == 640 * 4 for row in rows)


def hp360lx_dark(rows, left, top, right, bottom):
    return sum(value < 64 for row in rows[top:bottom] for value in row[left * 4:right * 4:4])


def hp360lx_introduction(rows):
    return (hp360lx_geometry(rows) and hp360lx_dark(rows, 0, 0, 640, 14) == 7367 and
            hp360lx_dark(rows, 0, 211, 640, 214) == 1283 and
            hp360lx_dark(rows, 10, 214, 220, 239) == 614)


def hp360lx_calibration_introduction(rows):
    return (hp360lx_geometry(rows) and hp360lx_dark(rows, 0, 0, 640, 14) == 7450 and
            hp360lx_dark(rows, 0, 211, 640, 214) == 1283 and
            hp360lx_dark(rows, 10, 214, 220, 239) == 614)


def hp360lx_target(rows, x, y):
    if not hp360lx_geometry(rows):
        return False
    return all(rows[y][4 * (x + delta)] < 64 and rows[y + delta][4 * x] < 64 and
               rows[y + delta][4 * (x + delta)] > 192 for delta in (-9, -5, 5, 9))


def hp360lx_calibration_accept(rows):
    # Three lines on a white panel, with no cross left on the screen.
    return hp360lx_geometry(rows) and [
        hp360lx_dark(rows, 100, y, 545, y + 15) for y in (15, 30, 45)
    ] == [617, 605, 543]


def hp360lx_world_clock(rows):
    # The inset World Clock panel with a dark title bar and a map to the right.
    return (hp360lx_geometry(rows) and hp360lx_dark(rows, 160, 9, 450, 21) > 2500 and
            hp360lx_dark(rows, 278, 61, 548, 205) > 5000 and
            hp360lx_dark(rows, 410, 9, 600, 21) <
            hp360lx_dark(rows, 88, 9, 278, 21))


def hp360lx_setup(core, root):
    """Enter the stock wizard, calibrate the pen and reach the World Clock page."""
    core.wait_frame(root / 'hp-introduction.png', hp360lx_introduction, 720)
    core.key(root, 'center', 350, timeout=90)
    core.wait_frame(root / 'hp-calibration-introduction.png',
                    hp360lx_calibration_introduction, 180)
    core.key(root, 'center', 350, timeout=90)
    for x, y in ((320, 120), (128, 48), (128, 192), (512, 192), (512, 48)):
        # Wait for the current cross before sending a tap to it.
        core.wait_frame(root / f'hp-target-{x}-{y}.png',
                        lambda rows: hp360lx_target(rows, x, y), 180)
        core.tap(root, x, y, hold_ms=500, timeout=90)
    core.wait_frame(root / 'hp-calibration-accept.png', hp360lx_calibration_accept, 180)
    core.key(root, 'center', 350, timeout=90)
    return core.wait_frame(root / 'hp-world-clock.png', hp360lx_world_clock, 240)


def zodiac_frame(rows):
    return rows is not None and len(rows) == 320 and len(rows[0]) == 480 * 4


def zodiac_panel(rows):
    """A wizard page with the blue side panel (Welcome, Touch Screen, Analog Controller)."""
    return zodiac_frame(rows) and rows[250][40] < 100 and rows[250][42] > 180


def zodiac_calibration_page(rows):
    """The stick calibration screens, with a purple title bar."""
    return zodiac_frame(rows) and rows[20][1200] < 80 and rows[20][1201] < 40 and rows[20][1202] > 130


def zodiac_target(rows, x, y):
    """A black stylus target (a cross of four petals) at x, y on the white calibration screen."""
    if not zodiac_frame(rows) or zodiac_panel(rows) or zodiac_calibration_page(rows):
        return False
    dark = sum(1 for yy in range(max(0, y - 18), min(320, y + 18)) for xx in range(max(0, x - 18), min(480, x + 18))
               if max(rows[yy][4 * xx:4 * xx + 3]) < 100)
    return dark > 150


def zodiac_launcher(rows):
    """Past the wizard: content on the screen (not the blank repaint, the side strip aside) and none of the wizard's pages."""
    if not zodiac_frame(rows) or zodiac_panel(rows) or zodiac_calibration_page(rows):
        return False
    return sum(1 for row in rows for x in range(0, 440, 2) if min(row[4 * x:4 * x + 3]) < 200) > 500


ZODIAC_STICK = ['0 stick 0 -100', '2000 stick 0 0', '3500 stick 0 100', '5500 stick 0 0', '7000 stick -100 0',
                '9000 stick 0 0', '10500 stick 100 0', '12500 stick 0 0', '14000 stick 0 -100', '15000 stick 71 -71',
                '16000 stick 100 0', '17000 stick 71 71', '18000 stick 0 100', '19000 stick -71 71',
                '20000 stick -100 0', '21000 stick -71 -71', '22000 stick 0 -100', '23000 stick 0 0']


def zodiac_setup(core, root):
    """The Zodiac's first-boot wizard (both models): touch calibration on three targets, the stick (Function
    held, then up, down, left, right and a circle), then Next through the last pages."""
    core.wait_frame(root / 'zodiac-welcome.png', zodiac_panel, 300)
    core.tap(root, 240, 160, hold_ms=300)
    time.sleep(4)
    core.tap(root, 240, 160, hold_ms=300)
    for x, y in ((20, 20), (459, 298), (240, 120)):
        core.wait_frame(root / f'zodiac-target-{x}-{y}.png', lambda rows: zodiac_target(rows, x, y), 60)
        core.tap(root, x, y, hold_ms=300)
    core.wait_frame(root / 'zodiac-analog.png', zodiac_panel, 60)
    time.sleep(1)
    core.tap(root, 440, 305, hold_ms=300)
    core.wait_frame(root / 'zodiac-function.png', zodiac_calibration_page, 60)
    time.sleep(1)
    core.key(root, 'function', 3000)
    time.sleep(2)
    # A socket runner's replay takes only the lines and waits for them to finish.
    try:
        core.replay(root, ZODIAC_STICK)
    except TypeError:
        core.replay(ZODIAC_STICK)
    time.sleep(26)
    # Next, Next, Next and Done sit under x=425 on their pages.
    for _ in range(8):
        core.tap(root, 425, 305, hold_ms=300)
        time.sleep(3)
        if zodiac_launcher(core.frame(root / 'zodiac-page.png')):
            break
    return core.wait_frame(root / 'zodiac-launcher.png', zodiac_launcher, 120)


def rx1950_today(rows):
    """The HP Today screen: the blue taskbar and softkey bar, and the dark blue body the wizard pages (white) don't have."""
    def blue(x, y):
        r, g, b = rows[y][4 * x:4 * x + 3]
        return b > r + 60
    def dark(x, y):
        r, g, b = rows[y][4 * x:4 * x + 3]
        return r < 60 and b > r + 40
    return (len(rows) == 320 and all(blue(x, 5) and blue(x, 312) for x in (5, 60, 120, 200, 235))
            and all(dark(x, 200) for x in (5, 235)))


def rx1950_welcome(rows):
    """The welcome page: white text on the blue picture."""
    return rows is not None and rows[200][22] > rows[200][20] + 60 and sum(
        1 for y in range(100, 160) for x in range(0, 240, 2) if rows[y][4 * x:4 * x + 3] == b'\xff\xff\xff') > 200


def rx1950_target(rows, x, y):
    """The alignment crosshair within 3 px of (x, y): dark pixels along both arms of a 17 px cross."""
    def dark(px, py):
        return 0 <= px < 240 and 0 <= py < 320 and max(rows[py][4 * px:4 * px + 3]) < 90

    def cross(cx, cy):
        return (sum(dark(cx + d, cy) for d in range(-8, 9)) >= 12 and sum(dark(cx, cy + d) for d in range(-8, 9)) >= 12
                and not dark(cx + 12, cy + 12))
    return any(cross(x + dx, y + dy) for dx in range(-3, 4) for dy in range(-3, 4))


def rx1950_setup(core, root):
    """The rx1950's first-boot wizard (240x320): tap to begin, five alignment targets, then location, stylus, pop-up
    menus (a tap and hold, Cut, another tap and hold, Paste), password (Skip) and complete. A tap on a page that has
    not settled is lost, so each step repeats until the screen changes."""
    def screen(name, top=135):
        # The title and instructions; a pop-up menu or a selection below them doesn't count as a new page.
        return b''.join(core.frame(root / name)[:top])

    def step(name, action, tries=5, wait=4, done=None, top=135):
        # top=60 compares the title alone, for a page whose demo animates its instructions (stylus).
        before = screen(name + '-before.png', top)
        for _ in range(tries):
            action()
            end = time.monotonic() + wait
            while time.monotonic() < end:
                time.sleep(1)
                rows = core.frame(root / (name + '.png'))
                if rows is not None and (done(rows) if done else b''.join(rows[:top]) != before):
                    # A page paints in stages: wait until two frames a second apart match.
                    for _ in range(10):
                        last = b''.join(rows[:top])
                        time.sleep(1)
                        rows = core.frame(root / (name + '.png'))
                        if rows is not None and b''.join(rows[:top]) == last:
                            return
                    return
        raise AssertionError(f'rx1950 wizard: {name} did not change the screen')

    # The welcome page appears when the OS is up, minutes after the splash.
    core.wait_frame(root / 'rx-welcome.png', rx1950_welcome, 600)
    step('rx-begin', lambda: core.tap(root, 120, 160, hold_ms=300), tries=60, wait=6,
         done=lambda rows: rows is not None and not rx1950_welcome(rows))
    for x, y in ((120, 160), (48, 62), (48, 258), (192, 258), (192, 62)):
        core.wait_frame(root / f'rx-target-{x}-{y}.png', lambda rows: rows is not None and rx1950_target(rows, x, y), 120)
        core.tap(root, x, y, hold_ms=800)
        time.sleep(3)
    time.sleep(12)
    nxt = lambda: core.tap(root, 205, 226, hold_ms=300)
    step('rx-location', nxt, top=60)
    step('rx-stylus', nxt, top=60)
    def hold_and_pick(hx, hy, px, py):
        core.tap(root, hx, hy, hold_ms=1800)
        time.sleep(1)
        core.tap(root, px, py, hold_ms=300)
    step('rx-cut', lambda: hold_and_pick(100, 157, 125, 166), wait=3)
    step('rx-paste', lambda: hold_and_pick(100, 180, 130, 221), wait=3)
    step('rx-done', nxt)
    step('rx-password', lambda: core.tap(root, 140, 226, hold_ms=300))
    step('rx-complete', lambda: core.tap(root, 120, 200, hold_ms=300), wait=10)
    return core.wait_frame(root / 'rx-today.png', rx1950_today, 120)


ZAURUS_TARGETS = ((31, 30), (31, 610), (449, 610), (449, 30), (241, 320))


def zaurus_cross(rows):
    """The touch-panel calibration target on the 480x640 frame: the (x, y) of the thin black cross, or None."""
    if rows is None or len(rows) != 640:
        return None

    def dark(px, py):
        return 0 <= px < 480 and 0 <= py < 640 and max(rows[py][4 * px:4 * px + 3]) < 90
    for x, y in ZAURUS_TARGETS:
        for dx in range(-3, 4):
            for dy in range(-3, 4):
                if (sum(dark(x + dx + d, y + dy) for d in range(-12, 13)) >= 20
                        and sum(dark(x + dx, y + dy + d) for d in range(-12, 13)) >= 20
                        and not dark(x + dx + 20, y + dy + 20)):
                    return x, y
    return None


def zaurus_dialog(rows):
    """The settings dialog after the calibration: dark blue title bar at the right edge."""
    return rows is not None and len(rows) == 640 and rows[300][4 * 455] < 30 and rows[300][4 * 455 + 2] > 100


def zaurus_launcher(rows):
    """Qtopia's launcher: the lavender striped background (blue well above green), which the setup pages don't have."""
    if rows is None or len(rows) != 640:
        return False
    marks = [rows[y][4 * x + 2] - rows[y][4 * x + 1] >= 40 for y in range(40, 600, 20) for x in range(60, 420, 20)]
    return sum(marks) * 5 > len(marks)


def zaurus_setup(core, root):
    """Qtopia's first boot on the Zaurus, with its Japanese text (boxes without the fonts) read by position only:
    a tap on the first page, five touch-panel targets, OK on the settings dialog, then the lower button on the
    pages after it until the launcher. The frame is the 480x640 panel, rotated."""
    end = time.monotonic() + 900
    # A NAND that comes already calibrated (TRIsoft's SL-C3000 one) opens on the settings dialog instead.
    while zaurus_cross(rows := core.frame(root / 'zaurus-page.png')) is None and not zaurus_dialog(rows):
        if time.monotonic() > end:
            raise AssertionError('zaurus first boot: no calibration target')
        core.tap(root, 240, 320, hold_ms=300)
        time.sleep(6)
    for _ in range(0 if zaurus_dialog(rows) else 5):
        target = core.wait_frame(root / 'zaurus-target.png', lambda rows: zaurus_cross(rows) is not None, 60)
        x, y = zaurus_cross(target)
        core.tap(root, x, y, hold_ms=400)
        time.sleep(3)
    core.wait_frame(root / 'zaurus-dialog.png', zaurus_dialog, 120)
    for _ in range(6):
        core.tap(root, 465, 607, hold_ms=300)
        time.sleep(5)
        if not zaurus_dialog(rows := core.frame(root / 'zaurus-after-ok.png')):
            break
    # Without more pages the launcher is up already, and a tap there would open the input method menu.
    for _ in range(0 if zaurus_launcher(rows) else 10):
        core.tap(root, 20, 495, hold_ms=300)
        time.sleep(5)
        if zaurus_launcher(core.frame(root / 'zaurus-next.png')):
            break
    return core.wait_frame(root / 'zaurus-launcher.png', zaurus_launcher, 60)


def revo_reset(core, root, hard, device):
    # Soft: the reset button, a warm boot with C: kept. Hard: a cold start with DRAM cleared.
    # frond prints nothing for either; both go through the splash screen before the desktop.
    desktop = functools.partial(revo_desktop, device=device)
    core.send('reset-hard' if hard else 'reset')
    core.wait_frame(root / 'reset-splash.png', lambda rows: not desktop(rows), 60)
    core.wait_frame(root / 'reset-desktop.png', desktop, 240)


def variant_recipe(device, variant=None):
    if variant is None:
        return rom_device(device)['setup']
    name = variant['id'] if isinstance(variant, dict) else variant
    if name != 'e2-denvfs' or not any(v['id'] == name for v in rom_device(device).get('firmware_variants', [])):
        raise ValueError(f'No qualified firmware variant recipe for {device}: {name}')
    return name


def treo650_pixels(rows, *samples):
    if rows is None or len(rows) != 320 or len(rows[0]) != 1280:
        return False
    observed = [(rows[y][4*x:4*x+3], colour) for x, y, colour in samples]
    if not any(any(pixel) for pixel, _ in observed):
        return False
    # PWM scales every RGB channel by the same brightness before capture.
    return any(all(pixel == bytes(channel * level // 255 for channel in colour)
                   for pixel, colour in observed) for level in range(1, 256))


def treo650_launcher(rows):
    return treo650_pixels(rows, (2, 4, (49, 0, 156)), (318, 27, (49, 0, 156)),
                          (314, 55, (0, 0, 0)), (310, 100, (0, 0, 0)),
                          (5, 252, (255, 255, 255)))


def treo650_phone(rows):
    return treo650_pixels(rows, (318, 27, (156, 207, 255)), (314, 55, (156, 207, 255)),
                          (5, 252, (49, 154, 255)))


def treo650_tip(rows):
    return treo650_pixels(rows, (160, 25, (49, 0, 156)), (2, 150, (49, 0, 156)),
                          (120, 291, (99, 207, 255)), (157, 293, (0, 0, 0)))


def treo650_open_launcher(core, root, filename, timeout=60):
    frame = root / filename

    def ready(rows):
        return treo650_launcher(rows) or treo650_phone(rows)

    rows = core.wait_frame(frame, lambda rows: ready(rows) or treo650_tip(rows), timeout)
    if treo650_tip(rows):
        core.tap(root, 155, 295, hold_ms=300)
        rows = core.wait_frame(frame, ready, 60)
    if not treo650_launcher(rows):
        core.key(root, 'home-key', hold_ms=300)
        core.wait_frame(frame, treo650_launcher, 60)


def treo650_language(rows):
    return treo650_pixels(rows, (2, 4, (49, 0, 156)), (96, 120, (49, 0, 156)),
                          (5, 252, (156, 207, 255)))


def treo650_keyboard(rows):
    return treo650_pixels(rows, (2, 4, (49, 0, 156)), (5, 252, (156, 207, 255)),
                          (143, 234, (49, 0, 156)), (154, 246, (49, 101, 255)))


def treo650_confirm_language(core, root):
    core.key(root, 'center', hold_ms=300)
    core.wait_frame(root / 'confirm-language.png', lambda rows: treo650_pixels(
        rows, (2, 4, (49, 0, 156)), (24, 48, (49, 0, 156)),
        (5, 252, (255, 255, 255))), 60)
    core.key(root, 'center', hold_ms=300)


TREO650_CALIBRATION = ((292, 292), (28, 28), (160, 160))


def treo650_calibration(rows, x, y):
    # Sprint starts at less than full brightness. Compare the red and green channels.
    return rows is not None and sum(
        1 for dy in range(-12, 13, 3) for dx in range(-12, 13, 3)
        if rows[y + dy][4 * (x + dx)] > 90
        and rows[y + dy][4 * (x + dx) + 1] * 3 < rows[y + dy][4 * (x + dx)]
    ) > 10


def treo650_setup_start(rows):
    return treo650_language(rows) or treo650_calibration(rows, *TREO650_CALIBRATION[0])


def treo650_setup(core, root):
    first = root / 'setup-start.png'
    rows = core.wait_frame(first, treo650_setup_start, 180)
    gsm = treo650_language(rows)
    if gsm:
        (root / 'language.png').write_bytes(first.read_bytes())
        treo650_confirm_language(core, root)
        core.wait_frame(root / 'keyboard.png', treo650_keyboard, 180)
        core.key(root, 38, hold_ms=300)  # Physical Z.
    for x, y in TREO650_CALIBRATION:
        core.wait_frame(root / f'calibrate-{x}-{y}.png', lambda rows: treo650_calibration(rows, x, y), 180)
        core.tap(root, x, y, hold_ms=300)
    core.wait_frame(root / 'date-time.png', lambda rows: treo650_pixels(
        rows, (2, 4, (49, 0, 156)), (120, 22, (49, 0, 156)),
        (14, 49, (0, 0, 0)) if gsm else (25, 65, (0, 0, 0)), (1, 300, (0, 48, 206))), 90)
    core.tap(root, 35, 304, hold_ms=300)
    core.wait_frame(root / 'setup-complete.png', lambda rows: treo650_pixels(
        rows, (2, 4, (49, 0, 156)), (168, 22, (49, 0, 156)),
        (171, 22, (255, 255, 255)), (25, 46, (0, 0, 0))), 75)
    core.tap(root, 110, 305, hold_ms=300)
    treo650_open_launcher(core, root, 'launcher.png')


def setup_device(device, core, root, variant=None):
    """Run the profile's measured setup recipe; unknown recipes fail before sending input."""
    recipe = variant_recipe(device, variant)
    try:
        run = SETUP_RECIPES[recipe]
    except KeyError:
        raise ValueError(f'No qualified setup recipe for {device}: {recipe}') from None
    return run(core, root, device) if recipe in MODEL_RECIPES else run(core, root)


# Recipes whose frame checks differ by model take the device as well.
MODEL_RECIPES = {'revo'}


SETUP_RECIPES = {'tx': tx_setup, 'e2': e2_setup, 'e2-denvfs': e2_denvfs_setup, 'e3': e3_setup,
                 'zire': zire_setup, 'zire31': zire31_setup, 'z22': z22_setup, 'tg50': tg50_setup, 'iiix': iiix_setup, 'iiix-hires': iiix_hires_setup,
                 'iii': iii_setup, 'pilot': pilot_setup, 'palmpilot': palmpilot_setup,
                 'dana': dana_setup, 'revo': revo_setup, 'zodiac': zodiac_setup, 'rx1950': rx1950_setup, 'zaurus': zaurus_setup, '5mx': five_mx_setup,
                 'sibo': sibo_setup, 'series5': series5_setup, 'osaris': osaris_setup, 'geofox': geofox_setup, 'hp-360lx': hp360lx_setup,
                 'treo650': treo650_setup}


def launcher_check(device, variant=None):
    recipe = variant_recipe(device, variant) if variant is not None else rom_device(device)['launcher']
    try:
        check = LAUNCHER_CHECKS[recipe]
    except KeyError:
        raise ValueError(f'No qualified launcher check for {device}: {recipe}') from None
    return functools.partial(check, device=device) if recipe in MODEL_RECIPES else check


LAUNCHER_CHECKS = {'wallpaper': launcher_wallpaper,
                   'e2-denvfs': e2_denvfs_launcher,
                   'wallpaper-upper': upper_wallpaper_launcher, 'tg50-clie': tg50_launcher,
                   'iiix': iiix_launcher, 'iii': iii_launcher, 'iiix-hires': iiix_hires_launcher, 'dana': dana_launcher,
                   'pilot': pilot_launcher, 'palmpilot': palmpilot_launcher,
                   'e3-stock': e3_launcher, 'zire31': zire31_launcher, 'z22': z22_launcher, 'revo': revo_desktop, '5mx': five_mx_desktop,
                   'zodiac': zodiac_launcher, 'rx1950': rx1950_today, 'zaurus': zaurus_launcher, 'sibo': sibo_system, 'series5': series5_desktop, 'osaris': osaris_desktop, 'geofox': geofox_desktop, 'hp-360lx': hp360lx_world_clock,
                   'treo650': treo650_launcher}


def tg50_date_time_prefs(rows):
    if rows is None or len(rows) != 320:
        return False
    purple = rows[12][480:483]
    white = sum(1 for y in range(180, 290, 5) for x in range(5, 315, 5)
                if min(rows[y][4*x:4*x+3]) > 230)
    return (purple[0] < 100 and purple[1] < 50 and purple[2] > 100 and
            min(rows[12][560:563]) > 230 and white > 1330)


def tg50_datebook(rows):
    if rows is None or len(rows) != 320:
        return False
    # The day view's dotted hour lines, spaced 22 pixels apart.
    return sum(1 for y in range(56, 277, 22)
               if sum(1 for x in range(50, 318) if max(rows[y][4*x:4*x+3]) < 220) > 120) >= 9


def tg50_formats(rows):
    return (rows is not None and len(rows) == 320 and
            sum(1 for x in range(320) if max(rows[68][4*x:4*x+3]) < 60) > 300)


def tg50_week_start(rows, monday):
    if not tg50_formats(rows):
        return False
    popup = sum(1 for y in range(222, 240) for x in range(145, 242)
                if max(rows[y][4*x:4*x+3]) < 80)
    m = max(rows[216][716:719]) < 80
    s = max(rows[205][736:739]) < 80
    return popup < 5 and m == monday and s != monday


def tg50_pref_menu(rows):
    return (rows is not None and len(rows) == 320 and
            sum(1 for y in range(30, 242, 2) if max(rows[y][1272:1275]) < 80) > 90)


def tg50_setting_category(rows):
    return (tg50_launcher(rows) and
            sum(1 for y in range(76, 93) for x in range(245, 311)
                if min(rows[y][4*x:4*x+3]) > 230) < 8)


def tg50_formats_from_prefs(core, root):
    frame = root / 'formats-frame.png'
    rows = core.wait_frame(frame, lambda rows: tg50_date_time_prefs(rows) or tg50_formats(rows), 60)
    if not tg50_formats(rows):
        core.tap(root, 245, 12, hold_ms=300)
        core.wait_frame(root / 'pref-menu.png', tg50_pref_menu, 30)
        core.tap(root, 254, 124, hold_ms=300)
        core.wait_frame(frame, tg50_formats, 30)


def tg50_open_formats(core, root):
    core.tap(root, 55, 71, hold_ms=300)
    core.wait_frame(root / 'setting-category.png', tg50_setting_category, 30)
    core.tap(root, 218, 98, hold_ms=300)
    tg50_formats_from_prefs(core, root)


def tg50_home(core, root, name):
    core.key(root, 'home-key', hold_ms=600)
    core.wait_frame(root / name, tg50_launcher, 60)


def tg50_erase_confirmation(rows):
    if rows is None:
        return False
    def black(left, top, right, bottom):
        return sum(max(rows[y][4*x:4*x+3]) < 80
                   for y in range(top, bottom) for x in range(left, right))
    return (black(0, 0, 320, 100) == 0 and black(0, 220, 320, 320) == 0 and
            black(50, 120, 270, 142) > 250 and black(75, 145, 245, 190) > 300)


def tg50_reset(core, root, hard):
    # A fixed Formats preference is guest-owned data, independent of the date and time zone.
    tg50_open_formats(core, root)
    core.wait_frame(root / 'marker-before.png', lambda rows: tg50_week_start(rows, False), 30)
    core.tap(root, 234, 211, hold_ms=300)
    core.wait_frame(root / 'week-menu.png', lambda rows: tg50_formats(rows) and
                    sum(1 for y in range(222, 240) for x in range(145, 242)
                        if max(rows[y][4*x:4*x+3]) < 80) > 200, 30)
    core.tap(root, 225, 232, hold_ms=300)
    core.wait_frame(root / 'marker-monday.png', lambda rows: tg50_week_start(rows, True), 30)
    core.send(f'save-session "{root / "marked.session"}"', 'wrote session')
    marked_hash = hashlib.sha256(session_file(root / 'marked.session').read_bytes()).hexdigest()
    tg50_home(core, root, 'marked-launcher.png')
    core.send('reset-hard' if hard else 'reset', 'Set speed mode', timeout=60)
    if hard:
        core.wait_frame(root / 'reset-erase.png', tg50_erase_confirmation, 60)
        core.key(root, 'up', hold_ms=600)
        core.wait_frame(root / 'reset-factory.png', lambda rows: tg50_setup_step(rows, 1), 120)
        tg50_setup(core, root)
        tg50_open_formats(core, root)
        core.wait_frame(root / 'marker-erased.png', lambda rows: tg50_week_start(rows, False), 30)
    else:
        core.wait_frame(root / 'reset-prefs.png', tg50_date_time_prefs, 120)
        tg50_formats_from_prefs(core, root)
        core.wait_frame(root / 'marker-retained.png', lambda rows: tg50_week_start(rows, True), 30)
    tg50_home(core, root, 'reset-launcher.png')
    core.key(root, 'hard1', hold_ms=600)
    core.wait_frame(root / 'reset-input.png', tg50_datebook, 60)
    tg50_home(core, root, 'reset-continued.png')
    assert hashlib.sha256(session_file(root / 'marked.session').read_bytes()).hexdigest() == marked_hash
    (root / 'postconditions.json').write_text(json.dumps(
        {'marker': 'Formats week start', 'before': 'Sunday', 'marked': 'Monday',
         'after': 'Sunday' if hard else 'Monday', 'new_input': 'Date Book',
         'final_screen': 'Sony launcher', 'home_hold_ms': 600,
         'marked_session_before': marked_hash,
         'marked_session_after': hashlib.sha256(session_file(root / 'marked.session').read_bytes()).hexdigest()}, indent=2) + '\n')


def iiix_reset(core, root, hard, launcher=iiix_launcher, setup=iiix_setup, target=iiix_target, datebook=None,
               form=iiix_title):
    """A soft reset keeps the finished setup and comes back to the launcher (4.1 by way of Date &
    Time); a hard reset asks to erase, takes Up, and starts setup again. Then new input: Date Book on the first app key, and
    the silkscreen Applications button back to the launcher."""
    marked = root / 'marked.session'
    core.send(f'save-session "{marked}"', 'wrote session')
    marked = session_file(marked)
    marked_hash = hashlib.sha256(marked.read_bytes()).hexdigest()
    core.send('reset-hard' if hard else 'reset', 'done', timeout=60)
    if hard:
        # The erase prompt is plain text with no title tab; Up confirms.
        core.wait_frame(root / 'reset-erase.png', lambda rows: rows is not None and not iiix_title(rows) and not launcher(rows) and
                        sum(iiix_dark(rows, x, y) for x in range(160) for y in range(160)) > 200, 60)
        core.key(root, 'up', hold_ms=300)
        # Some ROMs (m105, m125, m130, m515) go straight to the digitizer screen; iiix_setup handles both.
        core.wait_frame(root / 'reset-setup.png',
                        lambda rows: form(rows) or target(rows, 10, 10), 120)
        setup(core, root)
    else:
        # 4.1 opens Preferences at Date & Time after a soft reset; Applications leaves it.
        rows = core.wait_frame(root / 'reset-launcher.png', lambda rows: launcher(rows) or form(rows), 120)
        if not launcher(rows):
            (root / 'reset-prefs.png').write_bytes((root / 'reset-launcher.png').read_bytes())
            core.tap(root, 13, 178)
            core.wait_frame(root / 'reset-launcher.png', launcher, 60)
    core.key(root, 'hard1', hold_ms=300)
    core.wait_frame(root / 'reset-input.png', datebook or (lambda rows: iiix_title(rows) and not launcher(rows)), 60)
    core.tap(root, 13, 178)
    core.wait_frame(root / 'reset-continued.png', launcher, 60)
    assert hashlib.sha256(marked.read_bytes()).hexdigest() == marked_hash
    (root / 'postconditions.json').write_text(json.dumps(
        {'setup_after_reset': hard, 'new_input': 'Date Book', 'final_screen': 'launcher',
         'marked_session': marked_hash}, indent=2) + '\n')


def iii_reset(core, root, hard):
    """The Palm III resets like the IIIx; its launcher check tells the launcher from Preferences (3.0 setup)."""
    return iiix_reset(core, root, hard, launcher=iii_launcher, setup=iii_setup)


def pilot_datebook(rows):
    """The day view has dotted rules 11 pixels apart under the title."""
    return iiix_title(rows) and all(
        sum(iiix_dark(rows, x, y) for x in range(30, 158)) == 64 for y in range(39, 140, 11))


def pilot_reset(core, root, hard):
    return iiix_reset(core, root, hard, launcher=pilot_launcher, setup=pilot_setup,
                      target=pilot_target, datebook=pilot_datebook, form=pilot_form)


def palmpilot_reset(core, root, hard):
    return iiix_reset(core, root, hard, launcher=palmpilot_launcher, setup=palmpilot_setup,
                      target=pilot_target, datebook=pilot_datebook, form=pilot_form)


def e3_formats(rows):
    return (rows is not None and len(rows) == 480 and
            sum(max(rows[68][4*x:4*x+3]) < 60 for x in range(320)) > 300)


def e3_week_start(rows, monday):
    if not e3_formats(rows):
        return False
    popup = sum(max(rows[y][4*x:4*x+3]) < 80 for y in range(222, 240) for x in range(145, 242))
    m = max(rows[204][4*178:4*178+3]) < 80
    s = max(rows[204][4*183:4*183+3]) < 80
    return popup < 5 and m == monday and s != monday


def e3_open_formats(core, root):
    core.tap(root, 150, 280)
    # Preferences opens its category list; Formats is the second General entry.
    core.tap(root, 60, 104)
    core.wait_frame(root / 'formats.png', e3_formats, 30)


def e3_erase_confirmation(rows):
    if rows is None or len(rows) != 480:
        return False
    ink = lambda top, bottom: sum(max(rows[y][4*x:4*x+3]) < 80
                                 for y in range(top, bottom) for x in range(20, 300))
    return ink(10, 75) > 1500 and ink(250, 310) > 1500 and ink(330, 480) == 0


def e3_reset(core, root, hard):
    """Soft reset retains a Formats marker; hard reset erases it and repeats calibration."""
    e3_open_formats(core, root)
    core.wait_frame(root / 'marker-before.png', lambda rows: e3_week_start(rows, False), 30)
    core.tap(root, 234, 211)
    core.wait_frame(root / 'week-menu.png', lambda rows: e3_formats(rows) and
                    sum(max(rows[y][4*x:4*x+3]) < 80 for y in range(222, 240) for x in range(145, 242)) > 200, 30)
    core.tap(root, 225, 232)
    core.wait_frame(root / 'marker-monday.png', lambda rows: e3_week_start(rows, True), 30)
    machine = root / 'marked'
    core.send(f'save-session "{machine}"', 'wrote session')
    marked = machine / 'marked.frond'
    marked_hash = hashlib.sha256(marked.read_bytes()).hexdigest()
    core.tap(root, 32, 352)
    core.wait_frame(root / 'marked-launcher.png', e3_launcher, 30)
    core.send('reset-hard' if hard else 'reset', 'Set speed mode', timeout=60)
    if hard:
        core.wait_frame(root / 'reset-erase.png', e3_erase_confirmation, 120)
        core.key(root, 'up', hold_ms=600)
    e3_setup(core, root)
    e3_open_formats(core, root)
    core.wait_frame(root / 'marker-after.png', lambda rows: e3_week_start(rows, not hard), 30)
    core.tap(root, 32, 352)
    core.wait_frame(root / 'reset-launcher.png', e3_launcher, 30)
    core.key(root, 'hard1', hold_ms=300)
    core.wait_frame(root / 'reset-input.png', lambda rows: rows is not None and not e3_launcher(rows), 30)
    core.tap(root, 32, 352)
    core.wait_frame(root / 'reset-continued.png', e3_launcher, 30)
    assert hashlib.sha256(marked.read_bytes()).hexdigest() == marked_hash
    (root / 'postconditions.json').write_text(json.dumps(
        {'marker': 'Formats week start', 'before': 'Sunday', 'marked': 'Monday',
         'after': 'Sunday' if hard else 'Monday', 'new_input': 'Calendar',
         'final_screen': 'stock launcher',
         'marked_session': marked_hash}, indent=2) + '\n')


def e2_denvfs_formats(rows):
    return (rows is not None and len(rows) == 320 and
            sum(max(rows[68][4*x:4*x+3]) < 60 for x in range(320)) > 300)


def e2_denvfs_week_start(rows, monday):
    if not e2_denvfs_formats(rows):
        return False
    popup = sum(max(rows[y][4*x:4*x+3]) < 80 for y in range(222, 240) for x in range(145, 242))
    m = max(rows[204][4*178:4*178+3]) < 80
    s = max(rows[204][4*183:4*183+3]) < 80
    return popup < 5 and m == monday and s != monday


def e2_denvfs_open_formats(core, root):
    core.launch('Preferences')
    core.wait_frame(root / 'preferences.png', e2_denvfs_prefs, 30)
    core.tap(root, 60, 104)
    core.wait_frame(root / 'formats.png', e2_denvfs_formats, 30)


def e2_denvfs_erase_confirmation(rows):
    if rows is None or len(rows) != 320:
        return False
    def ink(top, bottom):
        return sum(max(rows[y][4*x:4*x+3]) < 80 for y in range(top, bottom) for x in range(320))
    return (ink(0, 120) == 0 and ink(120, 145) > 700 and ink(146, 168) > 500 and
            ink(170, 194) > 650 and ink(195, 320) == 0)


def e2_denvfs_reset(core, root, hard):
    """Soft reset retains the week-start preference; confirmed hard reset restores Sunday."""
    e2_denvfs_open_formats(core, root)
    core.wait_frame(root / 'marker-before.png', lambda rows: e2_denvfs_week_start(rows, False), 30)
    core.tap(root, 234, 211)
    core.wait_frame(root / 'week-menu.png', lambda rows: e2_denvfs_formats(rows) and
                    sum(max(rows[y][4*x:4*x+3]) < 80 for y in range(222, 240) for x in range(145, 242)) > 200, 30)
    core.tap(root, 225, 232)
    core.wait_frame(root / 'marker-monday.png', lambda rows: e2_denvfs_week_start(rows, True), 30)
    marked = root / 'marked'
    core.send(f'save-session "{marked}"', 'wrote session')
    marked_hash = hashlib.sha256(session_file(marked).read_bytes()).hexdigest()
    core.tap(root, 27, 352)
    core.wait_frame(root / 'marked-launcher.png', e2_denvfs_launcher, 30)
    core.send('reset-hard' if hard else 'reset', 'Set speed mode', timeout=60)
    if hard:
        core.wait_frame(root / 'reset-erase.png', e2_denvfs_erase_confirmation, 120)
        core.key(root, 'up', hold_ms=600)
    e2_denvfs_setup(core, root)
    e2_denvfs_open_formats(core, root)
    core.wait_frame(root / 'marker-after.png', lambda rows: e2_denvfs_week_start(rows, not hard), 30)
    core.tap(root, 27, 352)
    core.wait_frame(root / 'reset-launcher.png', e2_denvfs_launcher, 30)
    core.key(root, 'hard1', hold_ms=300)
    core.wait_frame(root / 'reset-input.png', lambda rows: rows is not None and not e2_denvfs_launcher(rows), 30)
    core.tap(root, 27, 352)
    core.wait_frame(root / 'reset-continued.png', e2_denvfs_launcher, 30)
    assert hashlib.sha256(session_file(marked).read_bytes()).hexdigest() == marked_hash
    (root / 'postconditions.json').write_text(json.dumps(
        {'marker': 'Formats week start', 'before': 'Sunday', 'marked': 'Monday',
         'after': 'Sunday' if hard else 'Monday', 'new_input': 'Calendar',
         'final_screen': 'de-NVFS launcher', 'marked_session': marked_hash}, indent=2) + '\n')


def iiix_hires_reset(core, root, hard):
    """The IIIx resets on a 320x320 LCD."""
    return iiix_reset(HalfCore(core), root, hard)


def z22_reset(core, root, hard):
    core.send('reset-hard' if hard else 'reset')
    if hard:
        def erase_prompt(rows):
            return rows is not None and len(rows) == 160 and rows[94][320:323] == bytes((119, 119, 119)) and any(
                rows[y][4*x] > 170 and rows[y][4*x+1] < 40 for y in range(100, 112) for x in range(116, 130))
        core.wait_frame(root / 'erase-prompt.png', erase_prompt, 180)
        core.key(root, 'up', hold_ms=600)
    else:
        core.wait_frame(root / 'reset-started.png', lambda rows: not z22_launcher(rows), 60)
    z22_setup(core, root)


def treo650_wait_reset(core, root):
    core.wait_frame(root / 'reset-started.png', lambda rows: not treo650_launcher(rows), 60)
    treo650_open_launcher(core, root, 'reset-launcher.png', 140)


def treo650_erase_prompt(rows):
    return treo650_pixels(rows, (47, 157, (156, 48, 0)), (163, 214, (156, 48, 0)),
                          (90, 16, (0, 0, 0))) or treo650_pixels(
        rows, (2, 4, (255, 255, 255)), (60, 128, (0, 0, 0)), (88, 182, (0, 0, 0)),
        (205, 136, (255, 255, 255)), (220, 165, (255, 255, 255)))


def treo650_reset(core, root, hard):
    core.send('reset-hard' if hard else 'reset')
    if hard:
        core.wait_frame(root / 'erase-prompt.png', treo650_erase_prompt, 90)
        core.key(root, 'up', hold_ms=300)
        core.wait_frame(root / 'reset-setup.png', treo650_setup_start, 140)
    else:
        treo650_wait_reset(core, root)


RESET_RECIPES = {'dana': dana_reset, 'tg50': tg50_reset, 'iiix': iiix_reset, 'iii': iii_reset, 'iiix-hires': iiix_hires_reset,
                 'pilot': pilot_reset, 'palmpilot': palmpilot_reset,
                 'e3': e3_reset, 'z22': z22_reset, 'e2-denvfs': e2_denvfs_reset, 'revo': revo_reset, 'sibo': sibo_reset, 'series5': series5_reset, 'osaris': osaris_reset, 'geofox': geofox_reset,
                 'treo650': treo650_reset}


def reset_recipe(device, variant=None):
    recipe = variant_recipe(device, variant)
    try:
        reset = RESET_RECIPES[recipe]
    except KeyError:
        raise ValueError(f'No measured reset recipe for {device}: {recipe}') from None
    return functools.partial(reset, device=device) if recipe in MODEL_RECIPES else reset
