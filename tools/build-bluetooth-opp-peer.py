#!/usr/bin/env python3
"""Build the virtual Bluetooth peer (OPP, SPP HotSync and tests, and the DUN phone) from the pinned provider's test host."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
REVISION = "82667d713949447d7c94725432c61b33689ae68a"


def run(*args, cwd=None):
    subprocess.run(list(map(str, args)), cwd=cwd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=ROOT / 'build/bluetooth-provider')
    parser.add_argument('--output', type=Path, default=ROOT / 'build/bluetooth-opp-peer')
    # The DUN phone's modem, PPP and slirp: libcommon.a and libcommon-net.a from the core.
    parser.add_argument('--common', type=Path, default=Path(os.environ.get('FROND_OBJ') or ROOT / 'build/out') / 'core/common')
    parser.add_argument('--test', action='store_true')
    args = parser.parse_args()
    source, output, common = args.source.resolve(), args.output.resolve(), args.common.resolve()
    for library in ('libcommon.a', 'libcommon-net.a'):
        if not (common / library).is_file():
            parser.error(f'{common / library} is missing (run make bluetooth-opp-peer)')
    revision = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=source, text=True).strip()
    changes = subprocess.check_output(['git', 'diff', '--no-ext-diff', '--no-color', 'HEAD'], cwd=source, text=True)
    if revision != REVISION or changes != (ROOT / 'tools/bluez-bdaddr.patch').read_text():
        parser.error('provider source must match the pinned revision and qualified extension')
    expected = subprocess.check_output(['git', 'show', REVISION + ':emulator/bthost.c'], cwd=source)
    original = (source / 'emulator/bthost.c').read_bytes()
    if original != expected:
        parser.error('bthost.c must match the pinned upstream source')
    output.mkdir(parents=True, exist_ok=True)
    stage = output / 'emulator'
    stage.mkdir(exist_ok=True)
    (stage / 'bthost.c').write_bytes(original)
    for patch in ('bluez-bthost-config.patch', 'bluez-bthost-stream.patch', 'bluez-bthost-msc.patch'):
        run('patch', '--batch', '-p1', '-i', ROOT / 'tools' / patch, cwd=output)
    patched = output / 'frond-bthost.c'
    shutil.copyfile(stage / 'bthost.c', patched)
    flags = ['-std=gnu11', '-O2', '-g', '-DHAVE_CONFIG_H', '-I' + str(source),
             '-I' + str(source / 'lib'), '-I' + str(source / 'emulator'), '-I' + str(output), '-I' + str(ROOT / 'tools')]
    objects = [source / 'emulator/smp.o', source / 'src/.libs/libshared-mainloop.a',
               source / 'lib/.libs/libbluetooth-internal.a']
    run('cc', *flags, '-c', patched, '-o', output / 'bthost.o')
    slirp = subprocess.check_output(['pkg-config', '--cflags', '--libs', 'slirp'], text=True).split()
    run('c++', '-std=c++17', '-O2', '-g', '-pthread', '-I' + str(ROOT / 'core/src/common'), *slirp, '-c', ROOT / 'tools/bluetooth-dun.cpp',
        '-o', output / 'bluetooth-dun.o')
    run('c++', '-std=c++17', '-O2', '-g', '-pthread', '-I' + str(ROOT / 'core/src/common'),
        '-c', ROOT / 'tools/bluetooth-hotsync.cpp', '-o', output / 'bluetooth-hotsync.o')
    run('cc', *flags, '-c', ROOT / 'tools/bluetooth-opp-peer.c', '-o', output / 'peer.o')
    run('c++', '-pthread', output / 'peer.o', output / 'bluetooth-dun.o', output / 'bluetooth-hotsync.o', output / 'bthost.o', *objects,
        common / 'libcommon-net.a', common / 'libcommon.a', *slirp, '-o', output / 'bluetooth-opp-peer')
    if args.test:
        # The bthost config check is in the dev/ checkout.
        config_test = ROOT / 'dev/tests/bluetooth-bthost-config.c'
        if config_test.exists():
            run('cc', *flags, config_test, *objects, '-o', output / 'config-test')
            run(output / 'config-test')
        run(output / 'bluetooth-opp-peer', '--selftest-dun')
        run(output / 'bluetooth-opp-peer', '--selftest-hotsync')
        run(output / 'bluetooth-opp-peer', '--selftest-spp')
    print('Built peer:', output / 'bluetooth-opp-peer')
    print('Provider source and executable unchanged; upstream bthost SHA256:', hashlib.sha256(original).hexdigest())


if __name__ == '__main__':
    main()
