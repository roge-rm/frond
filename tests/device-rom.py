#!/usr/bin/env python3
"""Real-firmware device checks. Missing private inputs are reported as skips.

The Zire 72 also runs its existing rejection, setup, storage and peripheral suite,
including the FROND_ZIRE_* opt-ins. The Z22 takes --boot-nand. For the Treo 650,
pass the updater's prepared ace-ipl and flash.bin as --nor and --nand.
--launcher adds measured setup and a fresh-process saved-session check.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import struct
import zlib
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
OBJ = Path(os.environ.get('FROND_OBJ') or ROOT / 'build/out')
# FROND_DEVICE_IMAGES is the firmware folder (deviceimages/palm).
sys.path.insert(0, str(ROOT / 'tools'))
from guest_process import run_guest
from palm_boot import CORE, CORE_68K, DEVICES_68K, PROFILES, ROM_DEVICES, Core, launcher_check, palm_images, setup_device, reset_recipe, session_file
from firmware_variants import firmware_variant
ZIRE_NOR = palm_images() / 'Palm/Zire-72/Palm-Zire72-nor.bin'
from guest_faults import check_diagnostics, describe, parse_contract, observed_faults
from boot_fixture import launcher_fixture


def core_for(device):
    """The runner for a device; reads CORE at call time so the harness can swap it."""
    return CORE_68K if device in DEVICES_68K else CORE



def sha(path):
    with session_file(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


# The firmware folder above deviceimages/palm, for the other families' private images.
IMAGES = Path(os.environ.get('FROND_DEVICE_IMAGES') or '/srv/downloads/backup/deviceimages/palm').parent
SIBO_MODELS = ('psion-3', 'acorn-pocket-book', 'psion-3a', 'acorn-pocket-book-2', 'psion-3c', 'psion-3mx',
               'psion-siena', 'psion-workabout', 'psion-workabout-mx')


def bytes_file(path, data):
    path.write_bytes(bytes(data))
    return path


def synthetic_suite(args):
    """Malformed TG50 inputs reject before creating a guest machine."""
    profile = next(p for p in PROFILES if p['name'] == args.device)
    if profile['cohort'] != 'tg50-nor':
        raise ValueError('--synthetic-rejection requires the TG50 NOR geometry')

    class ProfileRejectionTest(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            cls.temp = tempfile.TemporaryDirectory(prefix='device-rejection-', dir=ROOT / 'build')
            cls.root = Path(cls.temp.name)
            cls.nor = bytearray(profile['nor_bytes'])
            for at in (profile['header_offset'], profile['big_card_offset']):
                struct.pack_into('<I', cls.nor, at + 8, 0xfeedbeef)
                cls.nor[at + 0x10:at + 0x19] = b'PalmCard\0'
                struct.pack_into('<I', cls.nor, at + 0x6c, len(cls.nor) - at)
                struct.pack_into('<II', cls.nor, at + 0x80, profile['company_id'], profile['hal_id'])

        @classmethod
        def tearDownClass(cls):
            cls.temp.cleanup()

        def reject(self, data, message, *options, selected=True):
            image = self.root / 'synthetic.bin'
            image.write_bytes(data)
            command = [str(CORE), str(image), '--no-sound', '--run-for', '1']
            if selected:
                command += ['--device', args.device]
            # These commands exit before SoC construction, so they do not acquire an emulator.
            result = subprocess.run(command + list(options), capture_output=True, text=True, timeout=20,
                                    env={**os.environ, 'SDL_VIDEODRIVER': 'dummy', 'SDL_AUDIODRIVER': 'dummy'})
            output = result.stdout + result.stderr
            self.assertNotEqual(result.returncode, 0, output)
            self.assertIn(message, output)
            self.assertNotIn('Invalid instr', output)
            if args.evidence:
                with (args.evidence / 'synthetic-rejections.log').open('a') as log:
                    log.write(output + '\n')

        def session(self, *, name=None, nor=None, ram=None, display=None, nand=b'', sd=b''):
            nor = self.nor if nor is None else nor
            name = (name or args.device).encode().ljust(32, b'\0')
            header = struct.pack('<II', 0x19800819, 6) + name
            toc = struct.pack('<8I', display or profile['default_display_mode'], ram or profile['ram_min_bytes'],
                              0, len(nor), len(nand), 1, 1, len(sd))
            return header + toc + zlib.compress(bytes(nor) + nand + b'\0\0' + sd)

        def test_board_gate(self):
            if profile['runner_eligible']:
                # A concrete board must never run valid-looking synthetic NOR bytes.
                self.reject(self.session(), 'TG50 session requires complete RAM and CPU/peripheral state')
                return
            self.reject(self.nor, 'native board is not implemented')
            self.reject(self.nor, 'native board is not implemented', selected=False)
            self.reject(self.session(), 'native board is not implemented')

        def test_geometry_and_layout(self):
            for size in (len(self.nor)-1, len(self.nor)+1, 16 << 20, 8 << 20):
                self.reject(self.nor[:size] + bytes(max(0, size-len(self.nor))), 'invalid NOR size')
            for at in (8, profile['big_card_offset']+8, profile['big_card_offset']+0x80,
                       profile['big_card_offset']+0x84, profile['big_card_offset']+0x6c):
                bad = bytearray(self.nor)
                bad[at] ^= 1
                self.reject(bad, 'invalid NOR layout')
            nand = self.root / 'nand.bin'
            nand.write_bytes(b'\0')
            self.reject(self.nor, 'invalid NAND size', '--nand', str(nand))

        def test_identity_and_inputs(self):
            for at in (0x80, 0x84):
                bad = bytearray(self.nor)
                bad[at] ^= 1
                self.reject(bad, 'unknown ROM device identity')
                self.reject(bad, 'unknown ROM device identity', '--device', 'palm-e2', selected=False)
                if at == 0x84:
                    self.reject(bad, 'unknown ROM device identity', '--device', 'palm-tx', selected=False)
            for name in ('palm-e2', 'palm-zire-72', 'palm-tx'):
                self.reject(self.nor, 'does not match ROM', '--device', name, selected=False)
            for ram in ('0', '8', '17', '32'):
                self.reject(self.nor, 'unsupported RAM size', '--ram-size', ram)
            for display in ('160x160', '320x480'):
                self.reject(self.nor, 'unsupported display mode', '--display', display)
            self.reject(self.nor, 'requires a qualified device NOR image', '--fast-audio')
            replay = self.root / 'outside-screen.replay'
            replay.write_text('0 pen-down 160 320\n')
            self.reject(self.nor, 'invalid replay event', '--input-replay', str(replay))

        def test_any_firmware(self):
            # With --any-firmware and a named device a ROM nothing recognises starts, saves and reopens
            # without the flag (the session records it). A wrong size or no flag still refuses it.
            env = {**os.environ, 'SDL_VIDEODRIVER': 'dummy', 'SDL_AUDIODRIVER': 'dummy'}

            def run(*command):
                result = subprocess.run([str(CORE), *command, '--no-sound'], capture_output=True, text=True, timeout=60, env=env)
                return result.returncode, result.stdout + result.stderr

            image = self.root / 'palm-zire-72-blank.bin'
            image.write_bytes(bytes(14942208))
            saved = self.root / 'zire.frond'
            script = self.root / 'zire.txt'
            script.write_text(f'save-session {saved}\nquit\n')
            status, output = run(str(image), '--device', 'palm-zire-72')
            self.assertNotEqual(status, 0, output)
            # The flag without a device name changes nothing.
            status, output = run(str(image), '--any-firmware')
            self.assertNotEqual(status, 0, output)
            status, output = run(str(image), '--device', 'palm-zire-72', '--any-firmware', '--script', str(script))
            self.assertEqual(status, 0, output)
            self.assertIn('wrote session to', output)
            status, output = run(str(saved.with_suffix('')), '--run-for', '1')
            self.assertEqual(status, 0, output)
            self.assertIn('bounded run complete', output)
            short = self.root / 'short.bin'
            short.write_bytes(bytes(14942207))
            status, output = run(str(short), '--device', 'palm-zire-72', '--any-firmware', '--run-for', '1')
            self.assertNotEqual(status, 0, output)
            # Another device's ROM: refused for palm-e2, past the identity check with the flag (the size still fails).
            (self.root / 'synthetic.bin').write_bytes(bytes(self.nor))
            status, output = run(str(self.root / 'synthetic.bin'), '--device', 'palm-e2')
            self.assertIn('does not match ROM', output)
            status, output = run(str(self.root / 'synthetic.bin'), '--device', 'palm-e2', '--any-firmware')
            self.assertNotIn('does not match ROM', output)
            self.assertNotEqual(status, 0, output)
            # A Psion takes another Psion's ROM but never a non-EPOC file.
            blank = self.root / 'revo-blank.bin'
            blank.write_bytes(bytes(8 << 20))
            status, output = run(str(blank), '--device', 'psion-revo', '--any-firmware')
            self.assertNotEqual(status, 0, output)
            self.assertIn('Expected a supported EPOC ROM image', output)
            mc218 = Path('/srv/downloads/backup/deviceimages/psion/Ericsson/MC218/MC218_v1.05(259)_eng.bin')
            if mc218.is_file():
                status, output = run(str(mc218), '--device', 'psion-5mx')
                self.assertIn('This ROM requires', output)
                status, output = run(str(mc218), '--device', 'psion-5mx', '--any-firmware')
                self.assertNotIn('This ROM requires', output)

        def test_any_firmware_68k(self):
            # frond-68k: a ROM that isn't the named device's is refused, runs with --any-firmware --device, and its
            # saved session reopens with no flags. A session made without the flag loads as before.
            rom = Path('/srv/downloads/backup/deviceimages/palm/Palm/IIIx/Palm-IIIx-V-4.1-en.rom')
            if not rom.is_file() or not CORE_68K.is_file():
                self.skipTest('needs the Palm IIIx ROM and out/frond-68k')
            env = {**os.environ, 'SDL_VIDEODRIVER': 'dummy', 'SDL_AUDIODRIVER': 'dummy'}

            def run(*command, save=None):
                result = subprocess.run([str(CORE_68K), *command, '--no-sound'], capture_output=True, text=True, timeout=90,
                                        env=env, input=f'save-session {save}\nquit\n' if save else '')
                return result.returncode, result.stdout + result.stderr

            status, output = run('--rom', str(rom), '--device', 'palm-m100', '--check-rom')
            self.assertNotEqual(status, 0, output)
            odd, plain = self.root / 'odd.session', self.root / 'plain.session'
            status, output = run('--rom', str(rom), '--device', 'palm-m100', '--any-firmware', save=odd)
            self.assertIn('wrote session to', output)
            status, output = run('--rom', str(odd), '--run-for', '1')
            self.assertEqual(status, 0, output)
            self.assertIn('guest seconds', output)
            status, output = run('--rom', str(rom), '--device', 'palm-iiix', save=plain)
            self.assertIn('wrote session to', output)
            status, output = run('--rom', str(plain), '--device', 'palm-iiix', '--run-for', '1')
            self.assertEqual(status, 0, output)
            self.assertIn('guest seconds', output)

        def any_firmware_case(self, name, device, image, *extra, timeout=120):
            # An image the identity checks refuse: refused without the flag, starts and saves with --any-firmware
            # --device, and the saved machine reopens with no flags.
            env = {**os.environ, 'SDL_VIDEODRIVER': 'dummy', 'SDL_AUDIODRIVER': 'dummy'}

            def run(*command):
                result = subprocess.run([str(CORE), *command, '--no-sound'], capture_output=True, text=True,
                                        timeout=timeout, env=env)
                return result.returncode, result.stdout + result.stderr

            saved = self.root / f'{name}.frond'
            script = self.root / f'{name}.txt'
            script.write_text(f'save-session {saved}\nquit\n')
            status, output = run(str(image), *extra, '--device', device, '--run-for', '1')
            self.assertNotEqual(status, 0, output)
            status, output = run(str(image), *extra, '--device', device, '--any-firmware', '--script', str(script))
            self.assertEqual(status, 0, output)
            self.assertIn('wrote session to', output)
            status, output = run(str(saved.with_suffix('')), '--run-for', '1')
            self.assertEqual(status, 0, output)
            self.assertIn('bounded run complete', output)

        def refused_with_flag(self, device, image, message, *extra):
            result = subprocess.run([str(CORE), str(image), *extra, '--device', device, '--any-firmware', '--no-sound',
                                     '--run-for', '1'], capture_output=True, text=True, timeout=60,
                                    env={**os.environ, 'SDL_VIDEODRIVER': 'dummy', 'SDL_AUDIODRIVER': 'dummy'})
            output = result.stdout + result.stderr
            self.assertNotEqual(result.returncode, 0, output)
            self.assertIn(message, output)

        def test_any_firmware_sibo(self):
            # Every SIBO model: a ROM of its size with a V30 reset jump runs under the flag; a file without the jump
            # or of another size doesn't. Siena 4.08 is a real ROM Frond doesn't list.
            sizes = {p['name']: p['nor_bytes'] for p in PROFILES if p['name'] in SIBO_MODELS}
            self.assertEqual(set(sizes), set(SIBO_MODELS))
            for device, size in sizes.items():
                with self.subTest(device=device):
                    image = self.root / f'{device}.bin'
                    rom = bytearray(size)
                    rom[size - 16:size - 11] = b'\xea\0\0\0\xf0'
                    image.write_bytes(rom)
                    self.any_firmware_case(device, device, image)
                    image.write_bytes(bytes(size))
                    self.refused_with_flag(device, image, 'SIBO firmware does not match')
                    image.write_bytes(bytes(rom[:size // 2]))
                    self.refused_with_flag(device, image, 'SIBO firmware does not match')
            siena = IMAGES / 'psion/Psion/Siena/vine_v4.08f_eng.bin'
            if siena.is_file():
                self.any_firmware_case('siena-408', 'psion-siena', siena)

        def test_any_firmware_hp360lx(self):
            nk = IMAGES / 'winmobile/HP/320LX/hp_320lx_ce2/nk.bin'
            if not nk.is_file():
                self.skipTest('needs the HP CE 2.0 nk.bin')
            rom = bytearray(nk.read_bytes())
            # One file fewer in the ROM header's file count: the stock check fails, the kernel still boots.
            struct.pack_into('<I', rom, 0x9066ac + 48, struct.unpack_from('<I', rom, 0x9066ac + 48)[0] - 1)
            image = self.root / 'hp-other.bin'
            image.write_bytes(rom)
            self.any_firmware_case('hp-360lx', 'hp-360lx', image, timeout=180)
            image.write_bytes(rom[:-1])
            self.refused_with_flag('hp-360lx', image, 'firmware does not match')

        def test_any_firmware_z22(self):
            nand = IMAGES / 'palm/Palm/Z22/Palm-Z22-nand.bin'
            if not nand.is_file():
                self.skipTest('needs the Palm Z22 NAND')
            data = bytearray(nand.read_bytes())
            data[0x58] ^= 0x20  # the IPL's TIGA tag
            image = self.root / 'z22-other.bin'
            image.write_bytes(data)
            self.any_firmware_case('palm-z22', 'palm-z22', image)
            image.write_bytes(data[:-528])
            self.refused_with_flag('palm-z22', image, 'expected a raw Palm Z22 NAND image')

        def treo_other_messaging(self, ipl, flash):
            # A Treo made with --any-firmware and a stock GSM IPL (the apps' "Other" firmware) records the flag and has
            # no messaging, also after a save and a reopen with no flags; a stock machine keeps it.
            env = {**os.environ, 'SDL_VIDEODRIVER': 'dummy', 'SDL_AUDIODRIVER': 'dummy'}
            off = 'messaging is off on other firmware'
            messaging = ['--messaging-folder', str(self.root / 'messaging'), '--messaging-machine', 'treo-test']

            def run(*command):
                result = subprocess.run([str(CORE), *command, *messaging, '--no-sound'], capture_output=True, text=True,
                                        timeout=120, env=env)
                return result.returncode, result.stdout + result.stderr

            for name, extra, expect_off in (('treo-other-stock', ['--any-firmware'], True), ('treo-stock', [], False)):
                saved = self.root / f'{name}.frond'
                script = self.root / f'{name}.txt'
                script.write_text(f'save-session {saved}\nquit\n')
                status, output = run(str(ipl), '--nand', str(flash), '--device', 'palm-treo650', *extra, '--script', str(script))
                self.assertEqual(status, 0, output)
                self.assertIn('wrote session to', output)
                self.assertEqual(off in output, expect_off, output)
                status, output = run(str(saved.with_suffix('')), '--run-for', '1')
                self.assertEqual(status, 0, output)
                self.assertEqual(off in output, expect_off, output)

        def test_any_firmware_treo650(self):
            importer = OBJ / 'test-treo650-native-import'
            folder = IMAGES / 'palm/Palm/Treo-650'
            if not importer.is_file():
                self.skipTest('needs build/out/test-treo650-native-import')
            ran = False
            for updater in ('Treo_650_Updater_1_20_LAP.zip', 'Treo_650_Updater_1_12.zip'):
                if not (folder / updater).is_file():
                    continue
                ran = True
                with self.subTest(updater=updater):
                    ipl, flash = self.root / 'ace-ipl', self.root / 'flash.bin'
                    ipl.unlink(missing_ok=True)
                    flash.unlink(missing_ok=True)
                    subprocess.run([str(importer), '--extract', str(folder / updater), str(ipl), str(flash)], check=True,
                                   timeout=120)
                    data = bytearray(ipl.read_bytes())
                    data[-1] ^= 0xff  # padding at the end of the IPL
                    other = self.root / 'ace-ipl-other'
                    other.write_bytes(data)
                    self.any_firmware_case('treo-' + updater[19:23], 'palm-treo650', other, '--nand', str(flash))
                    # The DiskOnChip image is still checked.
                    self.refused_with_flag('palm-treo650', other, 'invalid DiskOnChip boot image', '--nand', str(other))
                    self.refused_with_flag('palm-treo650', bytes_file(self.root / 'short-ipl', data[:-1]),
                                           'requires the IPL and DiskOnChip image', '--nand', str(flash))
                    if 'LAP' in updater:
                        self.treo_other_messaging(ipl, flash)
            if not ran:
                self.skipTest('needs a Treo 650 updater')

        def test_sessions(self):
            self.reject(self.session(name='palm-e2'), 'session device profile does not match ROM', selected=False)
            self.reject(self.session(), "doesn't match the session", '--device', 'palm-e2', selected=False)
            self.reject(self.session(ram=32 << 20), 'unsupported RAM size')
            self.reject(self.session(display=6), 'unsupported display mode')
            self.reject(self.session(nand=b'\0'), 'invalid NAND size')
            self.reject(self.session(sd=bytes(512)), 'session SD card is not supported')
            bad = bytearray(self.nor)
            bad[profile['big_card_offset']+8] ^= 1
            self.reject(self.session(nor=bad), 'invalid NOR layout')
            self.reject(self.session(nor=self.nor[:-1]), 'invalid NOR size')
            self.reject(self.session()[:-2], 'invalid session image')

    return unittest.defaultTestLoader.loadTestsFromTestCase(ProfileRejectionTest)


def suite(args):
    variant = getattr(args, 'firmware_variant', None)
    primary = getattr(args, 'boot_nand', None) or args.nor
    if args.device == 'palm-zire-72' and args.nor is None:
        if args.sha256 and ZIRE_NOR.is_file() and sha(ZIRE_NOR) != args.sha256:
            raise ValueError('NOR does not match the requested SHA-256')
        if args.launcher:
            os.environ['FROND_ZIRE_LAUNCHER'] = '1'
        if args.evidence:
            os.environ['FROND_ZIRE_EVIDENCE'] = str(args.evidence)
        spec = importlib.util.spec_from_file_location('zire72_rom', ROOT / 'tests/zire72-rom.py')
        legacy = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(legacy)
        return unittest.defaultTestLoader.loadTestsFromModule(legacy)

    def session_args(path):
        timing = ['--emulated-time'] if args.device == 'palm-treo650' else []
        return [path, '--device', args.device, '--engine', getattr(args, 'engine', 'exact'), *timing]

    @unittest.skipUnless(primary and primary.is_file() and core_for(args.device).is_file(),
                         'private firmware or built core missing; pass --nor or --boot-nand')
    class DeviceRomTest(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            cls.inputs = [p for p in (primary, args.nand) if p is not None]
            cls.hashes = {str(p): sha(p) for p in cls.inputs}
            if args.sha256:
                assert cls.hashes[str(primary)] == args.sha256, 'Firmware does not match the inventoried hash'
            cls.root = args.evidence or Path(tempfile.mkdtemp(prefix=f'device-rom-{args.device}-', dir=ROOT / 'build'))
            cls.root.mkdir(parents=True, exist_ok=True)
            (cls.root / 'inputs.json').write_text(json.dumps(cls.hashes, indent=2) + '\n')
            cls.contract = getattr(args, 'fault_contract', None)
            if getattr(args, 'expected_faults', None):
                cls.contract_hash = args.fault_contract_hash
                (cls.root / 'expected-faults.json').write_bytes(args.fault_contract_bytes)
                (cls.root / 'expected-faults-identity.json').write_text(json.dumps(
                    {'source': str(args.expected_faults), 'sha256': cls.contract_hash}, indent=2) + '\n')
            cls.image = ['--device', args.device, primary, '--engine', getattr(args, 'engine', 'exact')]
            if args.nand:
                cls.image += ['--nand', args.nand]

        @classmethod
        def tearDownClass(cls):
            after = {str(p): sha(p) for p in cls.inputs}
            (cls.root / 'inputs-after.json').write_text(json.dumps(after, indent=2) + '\n')
            assert after == cls.hashes, 'private firmware changed'


        def check_phase(self, phase, path):
            text = path.read_text()
            try:
                observed = describe(observed_faults(text))
                (self.root / f'faults-{phase}.json').write_text(json.dumps(observed, indent=2) + '\n')
                check_diagnostics(text, phase, self.contract)
            except ValueError as error:
                self.fail(str(error))

        def test_boot(self):
            try:
                result = run_guest([str(core_for(args.device)), *map(str, self.image), '--no-sound', '--run-for', '12'],
                                   capture_output=True, text=True, timeout=args.boot_timeout,
                                   env={**os.environ, 'SDL_VIDEODRIVER': 'dummy', 'SDL_AUDIODRIVER': 'dummy'})
            except subprocess.TimeoutExpired as error:
                (self.root / 'boot.log').write_text((error.output or '') + (error.stderr or ''))
                raise
            (self.root / 'boot.log').write_text(result.stdout + result.stderr)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(args.device, result.stderr)
            self.check_phase('boot', self.root / 'boot.log')

        @classmethod
        def launcher_session(cls):
            """root/launcher.session, copied from the boot-once launcher fixture with its setup log and frames."""
            session = cls.root / 'launcher.session'
            if not session.exists():
                fixture = launcher_fixture(args.device, primary, args.nand,
                                           getattr(args, 'engine', 'exact'), variant)
                fixture.copy_logs(cls.root)
                fixture.copy_to(session)
            return session

        @unittest.skipUnless(args.launcher, 'pass --launcher for setup and session acceptance')
        def test_launcher_and_fresh_process_session(self):
            # The fixture's setup ran to the launcher, saved the session and quit cleanly when it was built.
            session = self.launcher_session()
            self.assertTrue(session_file(session).is_file())
            session_hash = sha(session)
            reopen = session_args(session)
            if args.device in ('psion-series5', 'oregon-osaris', 'geofox-one'):
                reopen[-1] = 'exact' if reopen[-1] == 'fast' else 'fast'
            reloaded = Core(reopen, self.root / 'reload.log')
            try:
                reloaded.wait_frame(self.root / 'reloaded.png', launcher_check(args.device, variant), 60)
            finally:
                self.assertEqual(reloaded.close(), 0)
            after_hash = sha(session)
            (self.root / 'session-identity.json').write_text(json.dumps(
                {'before_reload': session_hash, 'after_reload': after_hash}, indent=2) + '\n')
            self.assertEqual(after_hash, session_hash)
            errors = []
            for phase in ('setup', 'reload'):
                try:
                    self.check_phase(phase, self.root / (phase + '.log'))
                except self.failureException as error:
                    errors.append(str(error))
            self.assertFalse(errors, '\n'.join(errors))

        @unittest.skipUnless(args.launcher and args.device == 'palm-zire-31', 'Zire 31 stock ROM sleep check')
        def test_zire31_sleep_and_wake(self):
            core = Core(session_args(self.launcher_session()), self.root / 'sleep.log')
            launcher = launcher_check(args.device, variant)
            try:
                core.wait_frame(self.root / 'before-sleep.png', launcher, 30)
                core.key(self.root, 'power')
                core.wait_frame(self.root / 'sleep.png', lambda rows: rows is None, 20)
                core.key(self.root, 'power', hold_ms=25)
                core.wait_frame(self.root / 'after-wake.png', launcher, 20)
            finally:
                self.assertEqual(core.close(), 0)
            self.check_phase('sleep', self.root / 'sleep.log')

        @unittest.skipUnless(getattr(args, 'resets', False), 'pass --resets for measured functional reset flows')
        def test_reset_hard(self):
            self.run_reset(True)

        @unittest.skipUnless(getattr(args, 'resets', False), 'pass --resets for measured functional reset flows')
        def test_reset_soft(self):
            self.run_reset(False)

        def run_reset(self, hard):
            phase = 'reset-hard' if hard else 'reset-soft'
            root = self.root / phase
            root.mkdir()
            session = self.launcher_session()
            before_hash = sha(session)
            core = Core(session_args(session), root / 'guest.log')
            try:
                core.wait_frame(root / 'before.png', launcher_check(args.device, variant), 60)
                reset_recipe(args.device, variant)(core, root, hard)
                core.send(f'save-session "{root / "continued.session"}"', 'wrote session')
            finally:
                self.assertEqual(core.close(), 0)
            after_hash = sha(session)
            (root / 'session-identity.json').write_text(json.dumps(
                {'input_before': before_hash, 'input_after': after_hash,
                 'continued': sha(root / 'continued.session')}, indent=2) + '\n')
            self.assertEqual(after_hash, before_hash)
            self.check_phase(phase, root / 'guest.log')

        @unittest.skipUnless(args.launcher and args.device in DEVICES_68K, 'pass --launcher for a 68k device')
        def test_running_session_refusal_68k(self):
            # Damaged sessions loaded into a running frond-68k are refused and leave it running as it was.
            root = self.root / 'refusal'
            root.mkdir()
            good = session_file(self.launcher_session()).read_bytes()
            damaged = {'truncated': good[:-2], 'garbage': bytes(len(good)), 'empty': b''}
            # A session for another device: the same file with the name field changed.
            other = bytearray(good)
            other[8:40] = b'palm-tx'.ljust(32, b'\0')
            damaged['other-device'] = bytes(other)
            core = Core(session_args(self.launcher_session()), root / 'guest.log')
            try:
                core.wait_frame(root / 'before.png', launcher_check(args.device), 60)
                for name, data in damaged.items():
                    path = root / f'{name}.session'
                    path.write_bytes(data)
                    line = core.send(f'load-session "{path}"', ('session refused', 'loaded session'))
                    self.assertIn('machine unchanged', line, name)
                core.wait_frame(root / 'after.png', launcher_check(args.device), 30)
                if args.device == 'alphasmart-dana':
                    core.tap(root, 25, 30)
                else:
                    core.key(root, 'hard1', hold_ms=300)
                core.wait_frame(root / 'input.png', lambda rows: not launcher_check(args.device)(rows), 30)
            finally:
                self.assertEqual(core.close(), 0)
            self.check_phase('refusal', root / 'guest.log')

        @unittest.skipUnless(args.launcher and args.device in DEVICES_68K, 'pass --launcher for a 68k device')
        def test_saved_contrast_68k(self):
            if next(p for p in PROFILES if p['name'] == args.device)['colour_lcd']:
                self.skipTest('colour panels ignore contrast')
            # Contrast changes the LCD live and stays with the saved session.
            root = self.root / 'contrast'
            root.mkdir()

            def panel(rows):
                return max(row[x] for row in rows for x in range(0, len(row), 4))  # Red of the unlit panel.
            core = Core(session_args(self.launcher_session()), root / 'guest.log')
            try:
                normal = panel(core.wait_frame(root / 'normal.png', launcher_check(args.device), 60))
                core.send('display contrast=90', 'display:')
                dark = panel(core.wait_frame(root / 'dark.png', lambda rows: rows and panel(rows) < normal - 20, 30))
                core.send('window-snapshot "{}"'.format(root / 'window.png'), 'window snapshot')
                core.send(f'save-session "{root / "dark.session"}"', 'wrote session')
            finally:
                self.assertEqual(core.close(), 0)
            core = Core(session_args(root / 'dark.session'), root / 'reload.log')
            try:
                rows = core.wait_frame(root / 'reloaded.png', launcher_check(args.device), 60)
                self.assertEqual(panel(rows), dark)
            finally:
                self.assertEqual(core.close(), 0)

        @unittest.skipUnless(args.launcher and args.device not in DEVICES_68K and
                             (OBJ / 'test-device-session').is_file(),
                             'pass --launcher and build device-session-probe for running-state rollback')
        def test_running_session_rollback(self):
            result = run_guest([str(OBJ / 'test-device-session'), str(session_file(self.launcher_session()))],
                               capture_output=True, text=True, timeout=args.boot_timeout)
            (self.root / 'rollback.log').write_text(result.stdout + result.stderr)
            if result.returncode == 77:
                if self.contract is not None:
                    self.fail('explicit fault qualification requires supported running-state rollback')
                self.skipTest('running-state rollback probe does not support this board')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('continued guest input', result.stdout)
            self.check_phase('rollback', self.root / 'rollback.log')

    return unittest.defaultTestLoader.loadTestsFromTestCase(DeviceRomTest)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--device', required=True, choices=[p['name'] for p in PROFILES if p['device_type'] >= 0])
    parser.add_argument('--synthetic-rejection', action='store_true', help='test TG50 malformed inputs without private firmware')
    firmware = parser.add_mutually_exclusive_group()
    firmware.add_argument('--nor', '--rom', dest='nor', type=Path, help='NOR, or the ROM of a 68k device')
    firmware.add_argument('--boot-nand', type=Path, help='the Palm Z22 raw boot NAND')
    parser.add_argument('--nand', type=Path)
    parser.add_argument('--sha256', help='expected boot firmware SHA-256 from the private inventory')
    parser.add_argument('--engine', choices=('exact', 'fast'), default='exact')
    parser.add_argument('--variant', help='require this measured firmware variant; otherwise detect from the NOR')
    parser.add_argument('--launcher', action='store_true')
    parser.add_argument('--resets', action='store_true', help="run the profile recipe's measured functional resets")
    parser.add_argument('--expected-faults', type=Path,
                        help='private JSON of observed fault signatures/counts, requires --launcher, --resets and --sha256')
    parser.add_argument('--boot-timeout', type=float, default=300, help='boot deadline in seconds, including waiting for a slot')
    parser.add_argument('--evidence', type=Path, help='new directory, existing evidence is refused')
    parser.add_argument('--keyboard-session', type=Path, help='Dana 1.5 ready session for guest keyboard checks')
    parser.add_argument('--keyboard-probe', type=Path, help='FrondKeyboardProbe.prc for --keyboard-session')
    args = parser.parse_args()
    if args.device == 'palm-z22' and (args.nor or args.nand):
        parser.error('the Palm Z22 takes a single --boot-nand image')
    if args.boot_nand and args.device != 'palm-z22':
        parser.error('--boot-nand is for the Palm Z22')
    if args.device == 'palm-treo650' and not (args.nor and args.nand):
        parser.error('the Palm Treo 650 takes --nor ace-ipl and --nand flash.bin from treo650-make-flash.py --updater')
    if args.device in DEVICES_68K and args.engine == 'fast':
        parser.error('the Fast engine is not available for 68k devices')
    if args.boot_timeout <= 0:
        parser.error('--boot-timeout must be positive')
    if args.keyboard_session or args.keyboard_probe:
        if args.device != 'alphasmart-dana' or not (args.keyboard_session and args.keyboard_probe and args.evidence):
            parser.error('keyboard checks require Dana, --keyboard-session, --keyboard-probe and --evidence')
        if args.nor or args.nand or args.synthetic_rejection or args.resets or args.expected_faults or args.launcher or args.sha256 or args.variant:
            parser.error('keyboard checks use a ready session, without boot/reset checks')
        return subprocess.run([sys.executable, str(ROOT / 'tests/dana-input.py'),
            '--session', str(args.keyboard_session), '--probe', str(args.keyboard_probe),
            '--evidence', str(args.evidence), '--core', str(core_for(args.device))]).returncode
    try:
        profile = next(p for p in PROFILES if p['name'] == args.device)
        args.firmware_variant = firmware_variant(args.nor, profile) if args.nor and args.nor.is_file() else None
        if args.variant and (not args.firmware_variant or args.firmware_variant['id'] != args.variant):
            raise ValueError('--variant does not match the selected device and NOR')
        if args.resets:
            if not args.launcher:
                raise ValueError('--resets requires --launcher')
            reset_recipe(args.device, args.firmware_variant)
        if args.expected_faults:
            primary = args.boot_nand or args.nor
            if args.synthetic_rejection or not primary or not primary.is_file() or not core_for(args.device).is_file():
                raise ValueError('expected-faults qualification requires the original firmware and built core')
            if not (OBJ / 'test-device-session').is_file():
                raise ValueError('build device-session-probe before expected-faults qualification')
            args.fault_contract_bytes = args.expected_faults.read_bytes()
            args.fault_contract_hash = hashlib.sha256(args.fault_contract_bytes).hexdigest()
            args.fault_contract = parse_contract(args.fault_contract_bytes, device=args.device,
                actual_sha256=sha(primary), pinned_sha256=args.sha256,
                launcher=args.launcher, resets=args.resets)
        if args.synthetic_rejection:
            selected = synthetic_suite(args)
        else:
            if args.device not in ROM_DEVICES:
                raise ValueError('native board is not implemented for ' + args.device)
            selected = suite(args)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    if args.evidence:
        try:
            args.evidence.mkdir(parents=True, exist_ok=False)
        except FileExistsError:
            parser.error('Evidence directory already exists: ' + str(args.evidence))
    result = unittest.TextTestRunner(verbosity=2).run(selected)
    return 0 if result.wasSuccessful() else 1


if __name__ == '__main__':
    sys.exit(main())
