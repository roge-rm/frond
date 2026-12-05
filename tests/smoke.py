#!/usr/bin/env python3
"""Quick real-firmware check per device, for after shared core changes.

  tests/smoke.py sessions [DEVICE...]   cold boot through setup, save the machine folder build/smoke/machines/DEVICE/
  tests/smoke.py run [DEVICE...]        per device: app and tap, save and reload, supported media and sound

Sessions, firmware copies and everything made here stay private under build/smoke/. A device without a
ready session or firmware is skipped with the command that makes it. A new device is an entry in SMOKE.
FROND_CORE picks another core binary, like build/out/frond-jit (make frond-jit) for the Fast engine.
FROND_DEVICE_IMAGES is the firmware folder (the deviceimages/palm layout, with Palm/TX/ and so on below it); the
firmware steps are skipped without it. FROND_PSION_IMAGES supplies the private 5mx.bin, 5mx-254.bin (OEM build 254), mc218.bin,
pro.bin (v1.09 flash), pro-de.bin (German OS) and pro-en.img (raw CF with the patched English OS).
FROND_SIBO_IMAGES supplies the private SIBO ROMs (rom/, mame/pocketbk/ and mame/pocketbk2/).
DEVICE_EMULATOR_FIRMWARE supplies the private stock SDK ROMs used by count-check.
Sessions made before the folder layout (build/smoke/DEVICE.session) still load.
"""
import argparse
import array
import hashlib
import importlib.util
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT / 'tests'))
import palm_boot
from palm_boot import ROM_DEVICES
from sd_results import ControlError, export_if_ready, read_log

spec = importlib.util.spec_from_file_location('frond_run', ROOT / 'tools/frond-run.py')
frond_run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(frond_run)

CORE = Path(os.environ.get('FROND_CORE') or ROOT / 'out/frond').absolute()
# The 68k devices run in frond-68k; FROND_CORE_68K picks another binary.
CORE_68K = Path(os.environ.get('FROND_CORE_68K') or ROOT / 'out/frond-68k').absolute()
OUT = ROOT / 'build/smoke'
# FROND_DEVICE_IMAGES points at another copy of the firmware folder (deviceimages/palm).
PALM = palm_boot.palm_images() / 'Palm'
PSION = Path(os.environ.get('FROND_PSION_IMAGES', '/nonexistent/set-FROND_PSION_IMAGES')).absolute()
SIBO = Path(os.environ.get('FROND_SIBO_IMAGES', '/nonexistent/set-FROND_SIBO_IMAGES')).absolute()
DEVICE_EMULATOR = Path(os.environ.get('DEVICE_EMULATOR_FIRMWARE', '/nonexistent/set-DEVICE_EMULATOR_FIRMWARE')).absolute()
SDK = Path.home() / 'Projects/palm/palm-os-sdk/sdk-5r3'

# nor or boot_nand, and optional nand: read-only firmware under PALM. setup takes a cold boot to
# the launcher. app: database name launched from the launcher, taps: pen taps inside it, area: the part of
# the screen (x0, y0, x1, y1) the app and the taps change. reminder: a check in tools/palm_boot.py for a
# one-time setup reminder that comes due once the session is old enough, dismissed with OK (reminder_ok, default
# (50, 280)) before the steps.
SMOKE = {
    'palm-tx': {'nor': 'TX/Palm-TX-5.4-nor.bin', 'nand': 'TX/Palm-TX-5.4-nand.bin', 'setup': 'tx_setup',
                'app': 'Date Book', 'taps': [(100, 100)], 'area': (0, 0, 320, 448)},
    'palm-e2': {'nor': 'Tungsten-E2/Palm-Tungsten-E2-nor.bin', 'nand': 'Tungsten-E2/Palm-Tungsten-E2-nand.bin',
                'setup': 'e2_setup', 'app': 'Date Book', 'taps': [(100, 100)], 'area': (0, 0, 320, 320)},
    'palm-e2-franken': {'nor': PALM.parent / 'CloudpilotEmu/CloudPilot-Tungsten-E3v2.rom',
                         'nand': None, 'setup': 'e3_setup', 'app': 'Date Book',
                         'taps': [(31, 306)], 'area': (0, 0, 320, 320)},
    # The E3 and the E2 de-NVFS image open Date Book in its empty Agenda view; the tap picks Day view.
    # The E2 de-NVFS image: palm-e2 with the 6 MiB NOR named by FROND_TEST_E2_DENVFS_NOR; without it, skipped.
    'palm-e2-denvfs': {'device': 'palm-e2', 'nor': Path(os.environ['FROND_TEST_E2_DENVFS_NOR']).expanduser()
                       if os.environ.get('FROND_TEST_E2_DENVFS_NOR') else None,
                       'nand': None, 'setup': 'e2_denvfs_setup', 'app': 'Date Book',
                       'taps': [(31, 306)], 'area': (0, 0, 320, 320), 'optional': True},
    'palm-treo650': {'nor': 'Treo-650/ace-ipl', 'nand': 'Treo-650/initial-flash.bin',
                     'setup': 'treo650_setup', 'app': 'Calendar-PDat', 'taps': [(131, 14)],
                     'area': (0, 0, 320, 320), 'media': 'none', 'audio': 'speaker-focused'},
    'palm-treo650-sprint': {'device': 'palm-treo650', 'nor': 'Treo-650/sprint-ace-ipl',
                            'nand': 'Treo-650/sprint-initial-flash.bin', 'setup': 'treo650_setup',
                            'app': 'Calendar-PDat', 'taps': [(131, 14)], 'area': (0, 0, 320, 320),
                            'media': 'none', 'audio': 'speaker-focused'},
    'palm-zire-31': {'nor': 'Zire-31/Palm-Zire-31-nor.bin', 'nand': None, 'setup': 'zire31_setup',
                     'app': 'Calculator', 'taps': [(30, 100)], 'area': (0, 0, 160, 160),
                     'reminder': 'zire31_reminder', 'reminder_ok': (29, 140)},
    'palm-z22': {'boot_nand': 'Z22/Palm-Z22-nand.bin', 'setup': 'z22_setup',
                 'app': 'Calendar-PDat', 'taps': [(15, 153)], 'area': (0, 0, 160, 160),
                 'media': 'none', 'audio': 'speaker-focused'},
    'palm-zire-72': {'nor': 'Zire-72/Palm-Zire72-nor.bin', 'nand': None, 'setup': 'zire_setup',
                     'app': 'Calculator', 'taps': [(60, 200)], 'area': (0, 0, 320, 320),
                     'reminder': 'zire_reminder'},
    'sony-clie-tg50': {'nor': PALM.parent / 'Sony/CLIE-TG50/Sony-Clie-TG50-nor.bin',
                       'nand': None, 'setup': 'tg50_setup', 'app': 'Date Book',
                       'taps': [(100, 100)], 'area': (0, 0, 320, 320),
                       'media': 'memory-stick-focused-qualification', 'audio': 'sony-general'},
    'psion-revo': {'nor': PALM.absolute().parents[1] / 'psion/Psion/Revo/Revo_v1.06(390)_eng.bin',
                   'nand': None, 'setup': 'revo_setup', 'area': (0, 0, 480, 160)},
    'psion-3': {'nor': SIBO / 'rom/s3_v1.91f_eng.bin', 'sibo': True,
                   'keys': (342,), 'app': 'Word'},
    'acorn-pocket-book': {'nor': SIBO / 'mame/pocketbk/pb_v1.91f_acn.bin', 'sibo': True,
                   'keys': (342,), 'app': 'Write'},
    'psion-3a': {'nor': SIBO / 'rom/s3a_v3.40f_eng.bin', 'sibo': True,
                   'keys': (222,), 'app': 'Word'},
    'acorn-pocket-book-2': {'nor': SIBO / 'mame/pocketbk2/pb2_v1.30f_acn.bin', 'sibo': True,
                   'keys': (222,), 'app': 'Write'},
    'psion-3c': {'nor': SIBO / 'rom/oak_v5.20f_eng.bin', 'sibo': True,
                   'keys': (222,), 'app': 'Word'},
    'psion-3mx': {'nor': SIBO / 'rom/maple_v6.16f_eng.bin', 'sibo': True,
                   'keys': (222,), 'app': 'Word'},
    'psion-siena': {'nor': SIBO / 'rom/vine_v4.20f_eng.bin', 'sibo': True,
                   'keys': (210,), 'app': 'Word'},
    'psion-workabout': {'nor': SIBO / 'rom/w1_v2.40f_eng.bin', 'sibo': True,
                   'keys': (251, 205), 'app': 'Command processor'},
    'psion-workabout-mx': {'nor': SIBO / 'rom/w2mx_v7.20f_eng.bin', 'sibo': True,
                   'keys': (251, 205), 'app': 'Command processor'},
    'psion-series5': {'nor': PSION / 's5.bin', 'psion': True, 'word': (62, 260)},
    'oregon-osaris': {'nor': PSION / 'osaris.bin', 'psion': True, 'word': (-30, 20),
                       'area': (0, 0, 267, 200)},
    'geofox-one': {'nor': PSION / 'geofox.bin',
                   'psion': True, 'word_key': 94 + 5 * 12 + 2, 'area': (0, 0, 570, 320)},
    'psion-5mx': {'nor': PSION / '5mx.bin', 'psion': True, 'word': (72, 258)},
    'psion-5mx-254': {'device': 'psion-5mx', 'nor': PSION / '5mx-254.bin', 'psion': True, 'word': (72, 258)},
    'psion-mc218': {'nor': PSION / 'mc218.bin', 'psion': True, 'word': (457, 258)},
    'psion-5mx-pro': {'nor': PSION / 'pro.bin', 'os': PSION / 'pro-de.bin', 'psion': True, 'word': (72, 258)},
    'psion-5mx-pro-en': {'device': 'psion-5mx-pro', 'nor': PSION / 'pro.bin',
                        'cf': PSION / 'pro-en.img', 'psion': True, 'word': (72, 258)},
}


def classic(device, rom, size=(160, 160), app='Date Book', taps=((60, 60),), **extra):
    """A 68k device: its ROM under PALM (run by frond-68k), the launcher's first app and a tap in it. The setup
    recipe is the profile's. Card slots and sound aren't exercised here (media none, speaker only)."""
    recipe = palm_boot.rom_device(device)['setup']
    return dict({'nor': rom, 'nand': None, 'setup': palm_boot.SETUP_RECIPES[recipe].__name__, 'app': app,
                 'taps': list(taps), 'area': (0, 0, *size), 'media': 'none', 'audio': 'speaker-focused'}, **extra)


# Where the other firmware lives next to deviceimages/palm.
IMAGES = PALM.parent.parent
ZODIAC_ROM = PALM.parent / 'Tapwave/Zodiac-2/Tapwave-Zodiac-2-v1.1.rom'
RX1950 = IMAGES / 'winmobile/HP/iPAQ-rx1950/ipaq_rx1950_wm5'
ZAURUS = IMAGES / 'zaurus/Sharp'
# The C3000's HDD1 archives have empty LC Font files. The CF builder fills them from an 8 MiB CS0 dump of a real
# unit when FROND_ZAURUS_CS0 is set, and with placeholder fonts otherwise.
ZAURUS_CS0 = Path(os.environ['FROND_ZAURUS_CS0']).expanduser() if os.environ.get('FROND_ZAURUS_CS0') else None
SMOKE.update({
    # The Pilots and the OS 3 Palms.
    'pilot-1000': classic('pilot-1000', 'Pilot-1000/palmos10-en.rom'),
    'pilot-5000': classic('pilot-5000', 'Pilot-1000/palmos10-en.rom'),
    'pilot-personal': classic('pilot-personal', 'Pilot-Personal/Palm-OS-2.0-Personal-en.rom'),
    'pilot-professional': classic('pilot-professional', 'Pilot-Professional/Palm-OS-2.0-Pro-en.rom'),
    'palm-iii': classic('palm-iii', 'III/Palm-OS-3.0-en.rom', setup='classic_setup'),
    'palm-iiix': classic('palm-iiix', 'IIIx/Palm-IIIx-3.1-en.rom'),
    'palm-iiie': classic('palm-iiie', 'IIIx/Palm-IIIx-3.1-en.rom'),
    'palm-iiixe': classic('palm-iiixe', 'IIIxe/PalmIIIxe.rom'),
    'palm-iiic': classic('palm-iiic', 'IIIc/Palm-IIIc-4.1-en.rom', taps=((60, 60),)),
    'palm-v': classic('palm-v', 'V/Palm-V-3.3-en.rom'),
    'palm-vx': classic('palm-vx', 'Vx/Palm-Vx-4.1-en.rom'),
    'palm-m100': classic('palm-m100', 'm100/Palm-m100-3.51-en.rom'),
    'palm-m105': classic('palm-m105', 'm105/Palm-m105-3.5.1.rom', setup='classic_setup'),
    'palm-m125': classic('palm-m125', 'm125/Palm-m125-4.0.1.rom', setup='classic_setup'),
    'palm-m130': classic('palm-m130', 'm130/Palm-m130-4.0-en.rom', setup='classic_setup'),
    'palm-m500': classic('palm-m500', 'm500/Palm-m500-4.1-en.rom'),
    'palm-m505': classic('palm-m505', 'm505/Palm-m505-4.1-en.rom'),
    'palm-m515': classic('palm-m515', 'm515/Palm-m515-4.1-en.rom', setup='classic_setup'),
    'palm-m520': classic('palm-m520', 'm520/Palm-m520-stock.bin', size=(320, 320)),
    'sony-clie-t415': classic('sony-clie-t415', PALM.parent / 'Sony/CLIE-T415/extracted/Sony_T415.rom', size=(320, 320), setup='classic_hires_setup',
                              app='Date Book'),
    'ibm-workpad-c500': classic('ibm-workpad-c500', PALM.parent / 'IBM/WorkPad-C500/ibm_workpad_c500.rom', setup='classic_setup'),
    'alphasmart-dana': classic('alphasmart-dana', PALM.parent / 'AlphaSmart/Dana/AlphaSmart-Dana-1.5.rom',
                               size=(560, 160), taps=((100, 60),)),
    'alphasmart-dana-wireless': classic('alphasmart-dana-wireless', PALM.parent / 'AlphaSmart/Dana/AlphaSmart-Dana-1.5.rom',
                                        size=(560, 160), taps=((100, 60),)),
    # The Zodiacs run with nothing injected; both models take the one 1.1 ROM.
    'tapwave-zodiac-2': {'nor': ZODIAC_ROM, 'nand': None, 'setup': 'zodiac_setup', 'reload_only': True,
                         'area': (0, 0, 480, 320), 'media': 'none', 'audio': 'speaker-focused'},
    'tapwave-zodiac-1': {'nor': ZODIAC_ROM, 'nand': None, 'setup': 'zodiac_setup', 'reload_only': True,
                         'area': (0, 0, 480, 320), 'media': 'none', 'audio': 'speaker-focused'},
    # The rx1950 takes HP's CEBL.nbf and CEOS.nbf; Windows Mobile 5 has no Palm OS app launcher to name, so its
    # smoke is the save and reload of the settled Today screen (reload_only).
    'hp-ipaq-rx1950': {'nor': RX1950 / 'CEBL.nbf', 'nand': RX1950 / 'CEOS.nbf', 'setup': 'rx1950_setup',
                       'reload_only': True, 'area': (0, 0, 240, 320), 'media': 'none', 'audio': 'speaker-focused'},
    # The Zaurus models boot from their Sharp DBK; the C3000, C3100 and C3200 also need an internal disk made from
    # the model's HDD1 archive (hdd1), put in the machine folder before the first boot.
    'sharp-zaurus-sl-c1000': {'nor': ZAURUS / 'SL-C1000/recovery/extracted/C1000NAND240305/SYSTC100.DBK',
                              'nand': None, 'setup': 'zaurus_setup', 'reload_only': True,
                              'area': (0, 0, 480, 640), 'media': 'none', 'audio': 'speaker-focused',
                              'zaurus': True},
    'sharp-zaurus-sl-c3000': {'nor': ZAURUS / 'SL-C3000/recovery/SYSTC300.DBK', 'nand': None,
                              'hdd1': ZAURUS / 'SL-C3000/xlfag-hdd1/hdd1.tar.gz',
                              'font_rom': ZAURUS_CS0,
                              'setup': 'zaurus_setup', 'reload_only': True, 'area': (0, 0, 480, 640),
                              'media': 'none', 'audio': 'speaker-focused', 'zaurus': True},
    'sharp-zaurus-sl-c3100': {'nor': ZAURUS / 'SL-C3100/recovery/extracted/SYSTC310/SYSTC310.DBK', 'nand': None,
                              'hdd1': ZAURUS / 'SL-C3100/recovery/SLC3100SYSPART.zip',
                              'setup': 'zaurus_setup', 'reload_only': True, 'area': (0, 0, 480, 640),
                              'media': 'none', 'audio': 'speaker-focused', 'zaurus': True},
    'sharp-zaurus-sl-c3200': {'nor': ZAURUS / 'SL-C3200/recovery/extracted/SYSTC320/SYSTC320.DBK', 'nand': None,
                              'hdd1': ZAURUS / 'SL-C3200/recovery/SLC3200SYSPART.zip',
                              'setup': 'zaurus_setup', 'reload_only': True, 'area': (0, 0, 480, 640),
                              'media': 'none', 'audio': 'speaker-focused', 'zaurus': True},
    # The Revo Plus runs the Revo's ROM; the 618c has its own 16 MiB one. The HP 360LX runs HP's CE 2.0 nk.bin.
    'psion-revo-plus': {'nor': PALM.absolute().parents[1] / 'psion/Psion/Revo/Revo_v1.06(390)_eng.bin',
                        'nand': None, 'setup': 'revo_setup', 'area': (0, 0, 480, 160)},
    'psion-revo-618c': {'nor': PALM.absolute().parents[1] / 'psion/Psion/Revo-618c/Revo_v1.08(14)_chitr.bin',
                        'nand': None, 'setup': 'revo_setup', 'area': (0, 0, 480, 160)},
    'hp-360lx': {'nor': IMAGES / 'winmobile/HP/320LX/hp_320lx_ce2/nk.bin', 'nand': None, 'setup': 'hp360lx_setup',
                 'reload_only': True, 'area': (0, 0, 640, 240), 'media': 'none', 'audio': 'speaker-focused'},
})
PROBES = {'sd': 'FrondSDProbe.prc', 'audio': 'FrondAudioProbe.prc'}
SD_MIB = 32
SIBO_ENTER_KEYS = {'psion-3': 332, 'acorn-pocket-book': 332, 'psion-siena': 239}


# These releases boot straight to Today or Home. The delay is in guest milliseconds.
# The Standard right soft key is deviceEmulatorKey(1) in keys.h.
for release, rom, boot_ms, app, launch in (
    ('ppc2003se', 'Pocket PC 2003 SE (ARM, Device Emulator).bin', 35000, 'Calendar', (78, 120)),
    ('wm6', 'Windows Mobile 6 Professional (Device Emulator).bin', 35000, 'Contacts', (204, 307)),
    ('wm6std', 'Windows Mobile 6 Standard QVGA (Device Emulator).bin', 60000, 'Contacts', '18'),
    ('wm61', 'Windows Mobile 6.1 Professional (Device Emulator).bin', 35000, 'Contacts', (204, 307)),
    ('wm614', 'Windows Mobile 6.1.4 Professional (Device Emulator).bin', 35000, 'Contacts', (204, 307)),
    ('wm65', 'Windows Mobile 6.5 Professional (Device Emulator).bin', 75000, 'Contacts', (41, 307)),
    ('wm653', 'Windows Mobile 6.5.3 Professional (Device Emulator).bin', 75000, 'Contacts', (71, 303)),
):
    SMOKE['device-emulator-' + release] = {
        'device': 'microsoft-device-emulator', 'nor': DEVICE_EMULATOR / rom,
        'setup': 'device_emulator_setup', 'boot_ms': boot_ms, 'app': app, 'launch': launch,
    }


class Fail(Exception):
    pass


def required(device):
    """True when an optional device's FROND_REQUIRE_* switch is set, so a missing session fails."""
    return device == 'palm-e2-franken' and os.environ.get('FROND_REQUIRE_E3') == '1' or \
        device == 'palm-e2-denvfs' and os.environ.get('FROND_REQUIRE_E2_DENVFS') == '1'


def need(condition, message):
    if not condition:
        raise Fail(message)


class Run:
    """One core process on the desktop control socket, run under a heavy emulator slot."""

    def __init__(self, device, work, session=None, sound=None, timeout=900, extra=()):
        self.work, self.deadline = work, time.monotonic() + timeout
        self.socket_dir = tempfile.mkdtemp(prefix='frond-smoke-')
        address = str(Path(self.socket_dir) / 'control')
        listener = socket.socket(socket.AF_UNIX)
        listener.bind(address)
        listener.listen(1)
        # A device with no smoke entry runs from its session alone.
        cfg = SMOKE[device] if device in SMOKE or not session else {}
        if session:
            boot = [str(session)] + (['--device', cfg.get('device', device)] if device != 'palm-tx' else [])
        else:
            primary = cfg.get('boot_nand') or cfg['nor']
            boot = ['--device', cfg.get('device', device), str(PALM / primary)]
            if cfg.get('nand'):
                boot += ['--nand', str(PALM / cfg['nand'])]
            if cfg.get('zaurus'):
                # The C3000's NAND comes with its home partition made; only the later models are reset.
                boot += ['--work-folder', str(work)] + ([] if device == 'sharp-zaurus-sl-c3000' else ['--zaurus-factory-reset'])
                if (work / 'microdrive.img').is_file():
                    boot += ['--microdrive', str(work / 'microdrive.img'), '--microdrive-writable']
            for source, flag in (('os', '--psion-os'), ('cf', '--cf')):
                if cfg.get(source):
                    boot += [flag, str(cfg[source]), '--work-folder', str(work)]
        env = dict(os.environ, SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy')
        # Fast compiles in sync mode, so a run repeats; FROND_JIT_SYNC=0 tries the compile thread.
        env.setdefault('FROND_JIT_SYNC', '1')
        # Under a heavy emulator slot where the machine has heavy (not on a plain test host).
        if cfg.get('setup') == 'treo650_setup':
            boot.append('--emulated-time')
        core = CORE_68K if cfg.get('device', device) in palm_boot.DEVICES_68K else CORE
        command = (['heavy', 'emulator'] if shutil.which('heavy') else []) + [str(core), *boot, *map(str, extra), '--desktop-socket', address]
        if sound:
            env.update(SDL_AUDIODRIVER='disk', SDL_DISKAUDIOFILE=str(sound))
        else:
            command.append('--no-sound')
        self.log = (work / 'core.log').open('ab')
        self.log_start = self.log.tell()
        self.connection = None
        self.process = subprocess.Popen(command, stdout=self.log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                                        env=env, start_new_session=True)
        try:
            # 300 s for the core to connect, counted from when it has an emulator slot: while heavy waits for
            # one, the wait goes on as long as the process does.
            listener.settimeout(1)
            end = time.monotonic() + 300
            while True:
                try:
                    self.connection, _ = listener.accept()
                    break
                except socket.timeout:
                    pass
                need(self.process.poll() is None, f'the core exited ({self.process.returncode}) before it connected')
                if self.slot_queued():
                    end = time.monotonic() + 300
                need(time.monotonic() < end, 'the core did not connect in 300 s')
        except BaseException:
            frond_run.stop(self.process)
            self.log.close()
            raise
        finally:
            listener.close()
        # The run's time limit starts once the core is up.
        self.deadline = time.monotonic() + timeout
        self.control = frond_run.Control(self.connection, self.process, self.deadline, 60, [])
        need(self.control.line(self.deadline) == ['0', 'event', 'ready', ''], 'no ready event')
        self.boot = frond_run.SocketBoot(self.control, work)
        self.tap, self.wait_frame, self.frame = self.boot.tap, self.boot.wait_frame, self.boot.frame

    def slot_queued(self):
        """Whether heavy is still waiting for an emulator slot: its waiting note and the slot list are all the
        log has so far."""
        with (self.work / 'core.log').open('rb') as log:
            log.seek(self.log_start)
            lines = log.read().decode(errors='replace').splitlines()
        return bool(lines) and lines[0].startswith('heavy: all ') and all(
            line.startswith(('heavy: ', 'emulator ', 'build ')) for line in lines)

    def restart_clock(self, timeout):
        """The run's time limit starts again from now, for a core that waited while another started."""
        self.deadline = self.control.deadline = time.monotonic() + timeout

    def ready(self, seconds=60):
        self.control.retry_ready('guest-ready', '', seconds)

    def require(self, command, argument=''):
        result = self.control.request(command, argument)
        need(result['ok'], f'{command}: {result["code"]} {result["message"]}')
        return result

    def request(self, command, argument='', ok=True, deadline=None):
        """The request() that tests/sd_results.py expects."""
        result = self.control.request(command, argument, deadline)
        if ok is None:
            return result['ok'], result['message']
        if result['ok'] != ok:
            raise ControlError(result['code'], result['message'])
        return result['message']

    def install_and_launch(self, prc, name):
        self.ready()
        installed = self.control.retry_ready('install', prc, 60)
        if installed['code'] == 'needs-reset':
            self.require('reset')
            self.ready()
        self.control.retry_ready('launch-app', name, 60)

    def close(self):
        try:
            if self.process.poll() is None:
                self.control.request('quit')
                self.process.wait(timeout=30)
        except Exception:
            pass
        frond_run.stop(self.process)
        if self.connection:
            self.connection.close()
        self.log.close()
        shutil.rmtree(self.socket_dir, ignore_errors=True)


def differing(a, b, area):
    """Fraction of the pixels in area that differ between two frames."""
    x0, y0, x1, y1 = area
    count = sum(1 for y in range(y0, min(y1, len(a))) for x in range(x0, x1)
                if a[y][4 * x:4 * x + 3] != b[y][4 * x:4 * x + 3])
    return count / ((x1 - x0) * (y1 - y0))


def settled(run, path, area, seconds=30):
    """The frame once area has stayed the same for two seconds, else the last frame after seconds. Some apps draw in
    stages for several seconds (the T|X Date Book's Agenda view), and a tap or a save in between catches a half-drawn
    screen."""
    end, frames = time.monotonic() + seconds, []
    while True:
        rows = run.frame(path)
        frames = (frames + [rows])[-3:]
        if len(frames) == 3 and all(frames) and all(differing(frames[0], f, area) == 0 for f in frames[1:]):
            return rows
        if time.monotonic() > end:
            return rows
        time.sleep(1)


def card_image(path, host_file):
    with path.open('wb') as card:
        card.truncate(SD_MIB << 20)
    subprocess.run(['mformat', '-i', str(path), '-v', 'FROND', '::'], check=True, capture_output=True)
    subprocess.run(['mcopy', '-i', str(path), str(host_file), '::/HOST.TXT'], check=True)


def probe_digest(probe):
    """A digest of the files a probe is built from: its tests/palm/<probe>-probe.* files, the audio callback
    and the builder."""
    sources = sorted((ROOT / 'tests/palm').glob(probe + '-probe.*')) + [ROOT / 'tools/build-palm-probe.py']
    if probe == 'audio':
        sources.append(ROOT / 'tests/palm/audio-callback.c')
    digest = hashlib.sha256()
    for source in sources:
        digest.update(source.name.encode() + b'\0' + source.read_bytes())
    return digest.hexdigest()


def build_probes():
    """The SD and audio probe apps, built into build/smoke/probes/ and rebuilt when their sources change."""
    for probe, prc in PROBES.items():
        folder = OUT / 'probes' / probe
        stamp, digest = folder / 'sources.sha256', probe_digest(probe)
        if not (folder / prc).is_file() or not stamp.is_file() or stamp.read_text().strip() != digest:
            subprocess.run([sys.executable, str(ROOT / 'tools/build-palm-probe.py'), '--sdk', str(SDK), '--probe', probe,
                            '--output', str(OUT / 'probes' / probe)], cwd=ROOT, check=True, capture_output=True)
            stamp.write_text(digest + '\n')
    return {probe: OUT / 'probes' / probe / prc for probe, prc in PROBES.items()}


def sd_probe(run, path):
    """Waits for a complete SD probe run and checks the host file was read and matched.

    Palm OS 5.2.8 (Zire 72) reports vfsErrFileEOF (2A07) for a read that reaches the end, so that counts as read."""
    end = time.monotonic() + 90
    while time.monotonic() < end:
        if run.request('guest-ready', ok=None)[0] and export_if_ready(run.request, path):
            lines = read_log(path)
            begin = max((i for i, line in enumerate(lines) if line.startswith('begin ')), default=None)
            if begin is not None and lines[-1].startswith('complete '):
                fields = {line.split()[0]: line.split()[1:] for line in lines[begin:]}
                for key, ok in (('host-open', ('err=0000',)), ('host-read', ('err=0000', 'err=2A07')),
                                ('host-match', ('err=0000',)), ('guest-open', ('err=0000',)),
                                ('guest-read', ('err=0000', 'err=2A07')), ('guest-match', ('err=0000',)),
                                ('complete', ('err=0000',))):
                    need(fields.get(key, ['missing'])[0].upper().replace('ERR=', 'err=') in ok, f'SD probe {key}: {fields.get(key)}')
                need(fields['host-read'][1] == 'value=16', f'SD probe read {fields["host-read"][1]} bytes, not 16')
                return
        time.sleep(1)
    raise Fail('SD probe did not complete')


def pcm_check(path):
    """Signed 16-bit PCM from SDL's disk driver: real signal, not silence."""
    data = path.read_bytes() if path.is_file() else b''
    need(len(data) >= 4, 'no sound written')
    samples = array.array('h', data[:len(data) // 2 * 2])
    peak = max(abs(min(samples)), abs(max(samples)))
    loud = sum(1 for s in samples if abs(s) > 64)
    need(peak > 256 and loud > 4410, f'sound is silent (peak {peak}, {loud} loud samples)')
    return peak


def sony_general(rows):
    # The fixed General heading in the measured Sony Preferences page.
    return (rows is not None and len(rows) == 320 and
            [sum(max(rows[y][4*x:4*x+3]) < 80 for x in range(250, 318))
             for y in (6, 8, 10, 12, 14)] == [1, 5, 3, 13, 18])


def sony_beeper(run, work):
    run.boot.key(work, 'hard1', hold_ms=600)
    run.wait_frame(work / 'sound-datebook.png', palm_boot.tg50_datebook, 30)
    run.control.retry_ready('launch-app', 'Preferences', 60)
    run.wait_frame(work / 'sound-prefs.png',
                   lambda rows: sony_general(rows) or palm_boot.tg50_date_time_prefs(rows) or palm_boot.tg50_formats(rows), 30)
    run.boot.tap(work, 245, 12, hold_ms=300)
    run.wait_frame(work / 'sound-pref-menu.png', palm_boot.tg50_pref_menu, 30)
    run.boot.tap(work, 240, 145, hold_ms=300)
    run.wait_frame(work / 'sound-general.png', sony_general, 30)
    run.boot.replay(['1000 pen-down 189 114', '1300 pen-up',
                     '3000 pen-down 213 137', '3300 pen-up',
                     '6000 pen-down 189 146', '6300 pen-up',
                     '8000 pen-down 210 170', '8300 pen-up'])
    run.wait_frame(work / 'sound-selected.png', sony_general, 30)


def session_path(device):
    """The ready session of a device: its machine folder, else an older DEVICE.session, else the folder to make."""
    new = OUT / 'machines' / device
    old = OUT / f'{device}.session'
    return new if new.exists() or not old.exists() else old


def missing(device, action):
    cfg = SMOKE[device]
    if cfg.get('skip'):
        return cfg['skip']
    if action != 'sessions':
        return None
    if cfg.get('optional') and not cfg['nor']:
        return 'set FROND_TEST_E2_DENVFS_NOR to the 6 MiB E2 de-NVFS NOR'
    if cfg.get('psion') and not os.environ.get('FROND_PSION_IMAGES'):
        return 'set FROND_PSION_IMAGES to the private Psion fixtures'
    if cfg.get('sibo') and not os.environ.get('FROND_SIBO_IMAGES'):
        return 'set FROND_SIBO_IMAGES to the private SIBO fixtures'
    if cfg.get('setup') == 'device_emulator_setup' and not os.environ.get('DEVICE_EMULATOR_FIRMWARE'):
        return 'set DEVICE_EMULATOR_FIRMWARE to the private SDK ROM directory'
    if not (cfg.get('psion') or cfg.get('sibo') or cfg.get('setup') == 'device_emulator_setup' or cfg.get('optional')) and not os.environ.get('FROND_DEVICE_IMAGES'):
        return 'set FROND_DEVICE_IMAGES to the firmware folder (deviceimages/palm)'
    for name in (cfg.get('boot_nand') or cfg.get('nor'), cfg.get('nand'), cfg.get('os'), cfg.get('cf'), cfg.get('hdd1'),
                 cfg.get('font_rom')):
        if name and not (PALM / name).is_file():
            return f'firmware {PALM / name} is missing'
    return None


def workdir(device):
    work = OUT / 'work' / device
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True, mode=0o700)
    return work


def make_session(device):
    work = workdir(device)
    cfg = SMOKE[device]
    if cfg.get('hdd1'):
        # The internal disk of the Zaurus models that have one, made from the model's HDD1 archive.
        fonts = (['--font-rom', str(cfg['font_rom'])] if cfg.get('font_rom') else []) + (
            ['--require-fonts'] if 'font_rom' in cfg else [])
        subprocess.run([str(CORE), '--zaurus-cf', '--device', device, '--hdd1', str(cfg['hdd1']), *fonts,
                        '--output', str(work / 'microdrive.img')], check=True, capture_output=True)
    mde = cfg.get('setup') == 'device_emulator_setup'
    extra = ('--engine', 'fast', '--emulated-time') if mde else ()
    run = Run(device, work, extra=extra)
    try:
        if mde:
            device_emulator_setup(run, work, cfg['boot_ms'])
        elif cfg.get('psion') or cfg.get('sibo'):
            palm_boot.setup_device(cfg.get('device', device), run.boot, work)
        else:
            getattr(palm_boot, cfg['setup'])(run.boot, work)
            if palm_boot.rom_device(cfg.get('device', device))['os'] == 'palm-os' and cfg.get('setup') != 'treo650_setup':
                run.ready()
        time.sleep(1)
        if cfg.get('hdd1'):
            # A Zaurus with an internal disk can't be saved while it runs, so its sessions step ends at the launcher.
            return work
        session = OUT / 'machines' / device
        shutil.rmtree(session, ignore_errors=True)
        session.parent.mkdir(exist_ok=True)
        run.require('save', session)
        session.chmod(0o700)
    finally:
        run.close()


def clear_reminder(device, work, session):
    """Dismisses a due setup reminder and returns a session without it, or the session unchanged.

    The RTC follows the host clock, so an alarm set during setup comes due as soon as an older session loads,
    within a second, as it would on the real device."""
    run = Run(device, work, session)
    try:
        check = getattr(palm_boot, SMOKE[device]['reminder'])
        time.sleep(3)
        if not check(run.frame(work / 'reminder.png')):
            return session, None
        run.tap(work, *SMOKE[device].get('reminder_ok', (50, 280)))
        run.wait_frame(work / 'reminder-cleared.png', lambda rows: rows is not None and not check(rows), 30)
        run.ready()
        cleared = work / 'cleared.session'
        run.require('save', cleared)
        return cleared, 'setup reminder dismissed'
    finally:
        run.close()


def smoke_revo(device):
    work = workdir(device)
    area = SMOKE[device]['area']
    run = Run(device, work, session_path(device), extra=('--emulated-time',))
    try:
        desktop = run.boot.wait_frame(work / 'system.png', palm_boot.revo_desktop, 60)
        # Calc is on the icon strip below the LCD, in guest pen coordinates.
        run.boot.tap(work, 340, 195)
        # Wait for the operator buttons to finish painting before comparing saved frames.
        def calc_ready(rows):
            return palm_boot.revo_geometry(rows) and differing(desktop, rows, area) > .05 and sum(
                rows[y][4 * x] < 128 for y in range(65, 147) for x in range(345, 416)
            ) > 500

        calc = run.boot.wait_frame(work / 'calc.png',
                                   calc_ready, 30)
        run.require('save', work / 'saved.session')
    finally:
        run.close()
    run = Run(device, work, work / 'saved.session', extra=('--emulated-time',))
    try:
        run.boot.wait_frame(work / 'reloaded.png',
                            lambda rows: palm_boot.revo_geometry(rows) and differing(calc, rows, area) < .01,
                            30)
    finally:
        run.close()
    return ['Calc', 'save+reload']


def sibo_word(rows):
    if not rows:
        return False
    width, height = len(rows[0]) // 4, len(rows)
    pane = {(240, 80): 240, (240, 160): 204, (480, 160): 416}.get((width, height))
    if pane is None or any(len(row) != width * 4 for row in rows):
        return False

    def dark(top, bottom, left, right):
        return sum(pixel < 128 for row in rows[top:bottom] for pixel in row[4 * left:4 * right:4])

    # Word starts with an empty editor and its paragraph mark at the top left.
    # The new-file notification can briefly cover the bottom-right corner.
    return (dark(4, 12, 3, 16) >= 10 and dark(18, height - 20, 5, pane - 8) < 16 and
            dark(4, height - 20, pane - 1, pane) > height - 32)


def sibo_workabout_shell(rows):
    if not rows or len(rows) != 100 or len(rows[0]) != 240 * 4:
        return False
    prefix = sum(pixel < 128 for row in rows[2:14] for pixel in row[4:104:4])
    body = sum(pixel < 128 for row in rows[15:90] for pixel in row[4:-4:4])
    return prefix > 15 and body == 0


def sibo_app_frame(before, area, minimum):
    width, height = area[2:]
    previous = None

    def settled(rows):
        nonlocal previous
        drawn = (rows and len(rows) == height and len(rows[0]) == width * 4 and
                 sum(value < 128 for row in rows for value in row[::4]) > (width + height) // 2)
        if not drawn or palm_boot.sibo_system(rows, settled=False) or differing(before, rows, area) <= minimum:
            previous = None
            return False
        stable = previous is not None and differing(previous, rows, area) < .01
        previous = rows
        return stable

    return settled


def sibo_booted(run, path, seconds=60):
    """The System screen once it has held for two seconds. Reopening a SIBO session is a warm boot, and the first
    frames can still show the saved screen before the boot clears it, so keys sent then are lost."""
    end, streak = time.monotonic() + seconds, 0
    while True:
        rows = run.frame(path)
        streak = streak + 1 if palm_boot.sibo_system(rows) else 0
        if streak >= 3:
            return rows
        need(time.monotonic() < end, 'the System screen did not settle after the warm boot')
        time.sleep(1)


def copy_sibo_session(device, work):
    source = session_path(device)
    target = work / 'source'
    if source.is_dir():
        shutil.copytree(source, target)
    else:
        target = target.with_suffix('.frond')
        shutil.copy2(source, target)
    return target


def smoke_sibo(device):
    work = workdir(device)
    cfg = SMOKE[device]
    profile = ROM_DEVICES[device]
    height = profile['height']
    session = copy_sibo_session(device, work)
    for engine in ('exact', 'fast'):
        target = work / f'saved-{engine}'
        run = Run(device, work, session, extra=('--engine', engine, '--speed', 'uncapped', '--emulated-time'))
        try:
            sibo_booted(run, work / f'startup-{engine}.png')
            run.boot.replay([event for i, key in enumerate(cfg['keys'])
                             for event in (f'{i * 500} key-down {key}', f'{i * 500 + 180} key-up {key}')])
            selection = work / f'selected-{engine}.png'
            selected = run.frame(selection)
            if palm_boot.sibo_system(selected, settled=False):
                # Some saved machines select the app's list first.
                if not palm_boot.sibo_system(selected):
                    run.wait_frame(selection, palm_boot.sibo_system, 10)
                run.boot.key(work, SIBO_ENTER_KEYS.get(device, 190))
            check = sibo_workabout_shell if height == 100 else sibo_word
            run.wait_frame(work / f'app-{engine}.png', check, 30)
            run.require('save', target)
        finally:
            run.close()
        session = target
    return [cfg['app'], 'Exact → Fast', 'save+reload']


def device_emulator_frame(rows):
    return rows and len(rows) == 320 and len(rows[0]) == 240 * 4 and any(len(set(row)) > 8 for row in rows)


def device_emulator_setup(run, work, boot_ms):
    path = work / 'today.png'
    run.boot.replay([f'{boot_ms} snapshot {frond_run.quote_replay_path(path)}'])
    run.wait_frame(path, device_emulator_frame)


def smoke_device_emulator(device):
    cfg = SMOKE[device]
    work = workdir(device)
    area = (0, 0, 240, 320)
    run = Run(device, work, session_path(device), extra=('--engine', 'fast', '--emulated-time'))
    try:
        before = run.wait_frame(work / 'before.png', device_emulator_frame)
        launch = cfg['launch']
        if isinstance(launch, str):
            run.boot.key(work, launch)
        else:
            run.tap(work, *launch)
        previous = before

        def app_settled(rows):
            nonlocal previous
            if not device_emulator_frame(rows):
                return False
            settled = differing(rows, before, area) > .08 and differing(rows, previous, area) < .02
            previous = rows
            return settled

        app = run.wait_frame(work / 'app.png', app_settled)
        run.require('save', work / 'app')
    finally:
        run.close()
    run = Run(device, work, work / 'app', extra=('--engine', 'exact'))
    try:
        run.wait_frame(work / 'reopened.png',
                       lambda rows: device_emulator_frame(rows) and differing(rows, app, area) < .02)
    finally:
        run.close()
    return [cfg['app'], 'Fast → Exact', 'save+reload']


def smoke_reload(device):
    """A device with no app launcher to name: the settled screen survives a save and a reload in a new process."""
    work = workdir(device)
    area = SMOKE[device]['area']
    run = Run(device, work, session_path(device))
    try:
        time.sleep(3)
        first = run.frame(work / 'launcher.png')
        need(first is not None, 'the LCD is off')
        run.require('save', work / 'saved.session')
    finally:
        run.close()
    run = Run(device, work, work / 'saved.session')
    try:
        time.sleep(3)
        again = run.frame(work / 'reloaded.png')
        need(again and differing(first, again, area) < .02, 'the reloaded screen differs from the saved one')
    finally:
        run.close()
    return ['save+reload']


def smoke_psion_cf(device):
    """Open a stock app and verify both engine transitions and the shared CF sidecar."""
    work = workdir(device)
    cfg = SMOKE[device]
    launcher = palm_boot.launcher_check(cfg.get('device', device))
    session = work / 'source'
    shutil.copytree(session_path(device), session)
    first = None
    area = cfg.get('area', (0, 0, 570, 240))
    for engine, previous in (('exact', None), ('fast', 'exact'), ('exact', 'fast')):
        target = work / f'saved-{previous or "source"}'
        run = Run(device, work, session, extra=('--engine', engine, '--speed', 'uncapped', '--emulated-time'))
        try:
            if previous is None:
                desktop = run.wait_frame(work / 'system.png', launcher, 60)
                start = time.monotonic()
                if 'word_key' in cfg:
                    key = cfg['word_key']
                    run.boot.replay([f'0 key-down {key}', f'160 key-up {key}'])
                else:
                    run.tap(work, *cfg['word'])
                first = run.wait_frame(work / 'word.png',
                                       lambda rows: rows and not launcher(rows) and differing(desktop, rows, area) > .12, 60)
                print(f'     {device} Word from System in {time.monotonic() - start:.2f} wall s', flush=True)
                if run.request('cf-state') == 'none':
                    run.require('cf-create', '32')
            else:
                run.wait_frame(work / f'{previous}-to-{engine}.png',
                               lambda rows: rows and differing(first, rows, area) < .02, 60)
            need(run.request('cf-state') == 'inserted', 'saved CompactFlash is missing')
            if previous == 'fast':
                run.require('cf-eject')
                before = time.monotonic()
                exported = work / 'card.img'
                run.require('cf-export', exported)
                need(exported.stat().st_size >= 32 << 20, 'incomplete CF export')
                print(f'     {device} CF export ({exported.stat().st_size >> 20} MiB) in '
                      f'{time.monotonic() - before:.2f} wall s', flush=True)
            else:
                run.require('save', target)
                session = target
        finally:
            run.close()
    return ['Word', 'Exact → Fast → Exact', 'CompactFlash export']


def smoke(device, probes):
    cfg = SMOKE[device]
    work = workdir(device)
    session = session_path(device)
    steps = []
    if cfg.get('reminder'):
        session, cleared = clear_reminder(device, work, session)
        if cleared:
            steps.append(cleared)

    if cfg.get('media', 'sd') == 'sd':
        # A card holding HOST.TXT, read by the SD probe app.
        run = Run(device, work, session)
        try:
            host = work / 'HOST.TXT'
            host.write_bytes(b'Hello from host\n')
            card = work / 'card.img'
            card_image(card, host)
            run.ready()
            run.require('sd-insert', card)
            time.sleep(3)
            run.install_and_launch(probes['sd'], 'Frond SD probe')
            time.sleep(3)
            sd_probe(run, work / 'sd.zip')
            steps.append('sd')
        finally:
            run.close()

    elif cfg.get('media') == 'memory-stick-focused-qualification':
        steps.append('Memory Stick not exercised (covered by focused storage qualification)')

    # Sound, captured from SDL's disk audio driver.
    if cfg.get('audio') != 'speaker-focused':
        pcm = work / 'audio.raw'
        run = Run(device, work, session, sound=pcm)
        try:
            if cfg.get('audio', 'sndstream') == 'sony-general':
                sony_beeper(run, work)
            else:
                run.install_and_launch(probes['audio'], 'Frond audio probe')
            end = time.monotonic() + 40
            while True:
                time.sleep(2)
                try:
                    peak = pcm_check(pcm)
                    break
                except Fail:
                    if time.monotonic() > end:
                        raise
            source = 'Sony General beeper' if cfg.get('audio') == 'sony-general' else 'sound'
            steps.append(f'{source} (peak {peak})')
        finally:
            run.close()

    # An app, a tap in it, save, then reload in a new process. A running app may not answer guest-ready.
    run = Run(device, work, session)
    try:
        launcher = run.frame(work / 'launcher.png')
        if device == 'sony-clie-tg50':
            run.boot.key(work, 'hard1', hold_ms=600)
            run.wait_frame(work / 'datebook-ready.png', palm_boot.tg50_datebook, 30)
            run.ready()
        elif cfg.get('setup') == 'treo650_setup':
            run.boot.key(work, 'calendar', hold_ms=250)
            time.sleep(3)
        else:
            run.ready()
            run.control.retry_ready('launch-app', cfg['app'], 60)
            time.sleep(3)
        opened = settled(run, work / 'app.png', cfg['area'])
        need(opened and differing(launcher, opened, cfg['area']) > .05, f'{cfg["app"]} did not open')
        for x, y in cfg['taps']:
            run.tap(work, x, y)
        time.sleep(1)
        tapped = settled(run, work / 'tapped.png', cfg['area'])
        need(differing(opened, tapped, cfg['area']) > 0, 'the tap changed nothing')
        steps.append('app+tap')
        run.require('save', work / 'saved.session')
    finally:
        run.close()
    run = Run(device, work, work / 'saved.session')
    try:
        again = run.frame(work / 'reloaded.png')
        need(again and differing(tapped, again, cfg['area']) < .01, 'the reloaded screen differs from the saved one')
        steps.append('save+reload')
    finally:
        run.close()
    return steps


def list_devices(devices):
    """Prints each device's core, firmware files and setup recipe, and whether its firmware is on this machine."""
    bad = 0
    for device in devices:
        cfg = SMOKE[device]
        core = 'frond-68k' if cfg.get('device', device) in palm_boot.DEVICES_68K else 'frond'
        files = [cfg.get(k) for k in ('boot_nand', 'nor', 'nand', 'os', 'cf', 'hdd1', 'font_rom') if cfg.get(k)]
        recipe = cfg.get('setup') or 'psion'
        found = [(PALM / f).is_file() for f in files]
        ok = hasattr(palm_boot, recipe) or cfg.get('psion') or cfg.get('sibo') or recipe == 'device_emulator_setup'
        bad += not ok
        print(f'{device:28} {core:10} {recipe:16} firmware {"found" if found and all(found) else "missing"}'
              f'{"" if ok else "  NO RECIPE"}')
    return 1 if bad else 0


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('action', choices=['sessions', 'run', 'list'])
    p.add_argument('devices', nargs='*', choices=list(SMOKE))
    args = p.parse_args()
    for device in SMOKE:
        need(SMOKE[device].get('device', device) in ROM_DEVICES, f'{device} is not in tools/palm_boot.py')
    if args.action == 'list':
        return list_devices(args.devices or list(SMOKE))
    need(CORE.is_file(), 'build the core first: make')
    OUT.mkdir(parents=True, exist_ok=True)
    OUT.chmod(0o700)
    failed, probes = [], None
    for device in args.devices or list(SMOKE):
        started = time.monotonic()
        reason = missing(device, args.action)
        if reason:
            print(f'SKIPPED {device}: {reason}')
            if required(device):
                failed.append(device)
            continue
        try:
            if args.action == 'sessions':
                make_session(device)
                print(f'ok   {device}: build/smoke/machines/{device}/ ({time.monotonic() - started:.0f} s)', flush=True)
                continue
            if SMOKE[device].get('hdd1'):
                print(f'SKIPPED {device}: its internal disk machine can\'t be saved while it runs; sessions checks the setup only')
                continue
            if not session_path(device).exists():
                print(f'SKIPPED {device}: no ready session, make it with: make smoke-sessions')
                if required(device):
                    failed.append(device)
                continue
            cfg = SMOKE[device]
            if cfg.get('setup') == 'revo_setup':
                steps = smoke_revo(device)
            elif cfg.get('sibo'):
                steps = smoke_sibo(device)
            elif cfg.get('setup') == 'device_emulator_setup':
                steps = smoke_device_emulator(device)
            elif cfg.get('reload_only'):
                steps = smoke_reload(device)
            elif cfg.get('psion'):
                steps = smoke_psion_cf(device)
            else:
                if cfg.get('media', 'sd') == 'sd' or cfg.get('audio', 'sndstream') == 'sndstream':
                    probes = probes or build_probes()
                steps = smoke(device, probes or {})
            print(f'ok   {device}: {", ".join(steps)} ({time.monotonic() - started:.0f} s)', flush=True)
        except (Fail, ControlError, frond_run.RunError, AssertionError, OSError, subprocess.CalledProcessError) as error:
            print(f'FAIL {device}: {error} ({time.monotonic() - started:.0f} s; see build/smoke/work/{device}/)', flush=True)
            failed.append(device)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
