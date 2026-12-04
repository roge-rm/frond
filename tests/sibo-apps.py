#!/usr/bin/env python3
"""Capture stock SIBO apps in Exact and Fast from the smoke machine folders.

Make inputs with tests/smoke.py sessions DEVICE... and FROND_SIBO_IMAGES set.
Only a changed guest screen is reported automatically. The named screenshots
show whether the app reached its own screen or displayed a firmware error.
"""
import argparse
import json
import re
import shutil
import sys
import time
from dataclasses import dataclass
from pathlib import Path

import smoke
from smoke import palm_boot

@dataclass(frozen=True)
class SystemIcon:
    position: int


@dataclass(frozen=True)
class StandardApp:
    right_moves: int


CLAMSHELL = {
    'Data': 200, 'Word': 222, 'Agenda': 210, 'Time': 199,
    'World': 221, 'Calc': 209, 'Sheet': 198,
}
APPS = {
    'psion-3': {'Data': 334, 'Word': 342, 'Agenda': 351, 'Time': 335,
                'World': 343, 'Calc': 352, 'Sheet': 336, 'Program': (328, 342)},
    'acorn-pocket-book': {'Cards': 334, 'Write': 342, 'Time': 335, 'Calc': 343, 'Abacus': 351},
    'psion-3a': {**CLAMSHELL, 'Spell': SystemIcon(7), 'Patience': SystemIcon(8),
                 'Record': (219, 199), 'Program': (219, 222)},
    'acorn-pocket-book-2': {'Cards': 200, 'Write': 222, 'Schedule': 210, 'Time': 199,
                            'World': 221, 'Calc': 209, 'Abacus': 198,
                            'Spell': SystemIcon(7), 'Record': (219, 199), 'Plotter': SystemIcon(9),
                            'Program': (219, 222)},
    'psion-3c': {**CLAMSHELL, 'Jotter': 220, 'Spell': SystemIcon(8), 'Files': SystemIcon(10),
                 'Sound': (219, 199), 'Patience': (219, 210), 'Program': (219, 222),
                 'Script': StandardApp(3), 'Comms': StandardApp(2)},
    'psion-3mx': {**CLAMSHELL, 'Jotter': 220, 'Spell': SystemIcon(8), 'Files': SystemIcon(10),
                  'Sound': (219, 199), 'Patience': (219, 210), 'Program': (219, 222),
                 'Script': StandardApp(3), 'Comms': StandardApp(2)},
    'psion-siena': {'Data': 265, 'Word': 210, 'Agenda': 221, 'Time': 232,
                   'World': 243, 'Calc': 254, 'Sheet': 253, 'Program': SystemIcon(7)},
    'psion-workabout': {
        'Command processor': '', 'Calc': 'calc', 'Comms': 'comms', 'Data': 'data',
        'Word': 'word', 'Wand': 'wandapp', 'Scanner': 'scanapp',
        'LCD test': 'lcdtest', 'Beeper test': 'beeptest',
    },
    'psion-workabout-mx': {
        'Command processor': '', 'Calc': 'calc', 'Comms': 'comms', 'Data': 'data', 'Word': 'word',
        'Demo manager': 'demman', 'FTP demo': 'ftpdem', 'Infrared demo': 'irdem',
        'Infrared print': 'irprint', 'Infrared monitor': 'irsniff', 'Scanner': 'scanapp',
        'LCD test': 'lcdtest',
    },
}
SYSTEM = {
    'psion-3': 350, 'acorn-pocket-book': 350, 'psion-3a': 211, 'acorn-pocket-book-2': 211,
    'psion-3c': 211, 'psion-3mx': 211, 'psion-siena': 276,
}


def press(run, *keys):
    run.boot.replay([event for i, key in enumerate(keys)
                     for event in (f'{i * 450} key-down {key}', f'{i * 450 + 170} key-up {key}')])


def chord(run, modifier, key):
    run.boot.replay([f'0 key-down {modifier}', f'30 key-down {key}',
                     f'180 key-up {key}', f'210 key-up {modifier}'])


def open_icon(run, device, icon, selection):
    right, escape = {
        'psion-3': (285, 358), 'acorn-pocket-book': (285, 358), 'psion-siena': (248, 264),
    }.get(device, (191, 275))
    enter = smoke.SIBO_ENTER_KEYS.get(device, 190)
    press(run, escape, escape, *([right] * icon.position))
    run.wait_frame(selection, palm_boot.sibo_system, 10)
    press(run, enter)


def install_standard(run, device, app, folder, name, before, area):
    # The 3c and 3mx add the icon just before the current selection.
    press(run, 275, 275)
    chord(run, 197, 227)
    dialogue = folder / f'{name}-install.png'
    run.wait_frame(dialogue, smoke.sibo_app_frame(before, area, .006), 10)
    press(run, *([191] * app.right_moves))
    run.wait_frame(dialogue, smoke.sibo_app_frame(before, area, .006), 10)
    press(run, 190)
    run.wait_frame(folder / f'{name}-installed.png', palm_boot.sibo_system, 10)
    open_icon(run, device, SystemIcon(0), folder / f'{name}-selected.png')


def startup(run, device, path, first):
    if not first:
        if device in SYSTEM:
            press(run, SYSTEM[device])
            try:
                return run.wait_frame(path, palm_boot.sibo_system, 3)
            except smoke.frond_run.RunError:
                pass
        run.require('reset')
    return run.wait_frame(path, palm_boot.sibo_system, 60)


def patience_board(rows):
    if not rows or len(rows) != 160 or len(rows[0]) != 480 * 4:
        return False
    # The dealt cards can move while the score bar is already painted.
    cards = sum(value < 128 for row in rows[45:110] for value in row[260:1880:4])
    score = sum(value < 128 for row in rows[130:152] for value in row[260:1880:4])
    return cards > 4500 and score > 1500


def safe_name(text):
    return re.sub(r'[^a-z0-9]+', '-', text.lower())


def device_apps(device, engine, folder, apps):
    profile = palm_boot.ROM_DEVICES[device]
    area = (0, 0, profile['width'], profile['height'])
    session = smoke.copy_sibo_session(device, folder)
    extra = ['--engine', engine, '--speed', 'uncapped', '--emulated-time']
    if 'Comms' in apps:
        extra.extend(['--serial', 'pty'])
    run = smoke.Run(device, folder, session, extra=extra)
    results = {}
    try:
        for index, name in enumerate(apps):
            label = safe_name(name)
            try:
                before = startup(run, device, folder / f'{label}-startup.png', index == 0)
                kind = APPS[device][name]
                if isinstance(kind, SystemIcon):
                    open_icon(run, device, kind, folder / f'{label}-selected.png')
                elif isinstance(kind, StandardApp):
                    install_standard(run, device, kind, folder, label, before, area)
                elif isinstance(kind, str):
                    press(run, 251, 205)
                    if kind:
                        before = run.wait_frame(folder / f'{label}-prompt.png', smoke.sibo_workabout_shell, 15)
                        run.require('sibo-barcode', kind)
                        deadline = min(run.deadline, time.monotonic() + 15)
                        while run.require('replay-state')['code'] != 'finished':
                            smoke.frond_run.pause(.1, deadline)
                        press(run, 205)
                elif isinstance(kind, tuple):
                    chord(run, *kind)
                else:
                    press(run, kind)
                if device in SYSTEM and isinstance(kind, (int, tuple)):
                    selection = folder / f'{label}-selected.png'
                    selected = run.frame(selection)
                    if palm_boot.sibo_system(selected, settled=False):
                        if not palm_boot.sibo_system(selected):
                            run.wait_frame(selection, palm_boot.sibo_system, 10)
                        press(run, smoke.SIBO_ENTER_KEYS.get(device, 190))

                result = folder / f'{label}.png'
                if kind == '':
                    check = smoke.sibo_workabout_shell
                elif name == 'Patience':
                    check = patience_board
                else:
                    check = smoke.sibo_app_frame(before, area, .006)
                run.wait_frame(result, check, 15)
                results[name] = result.name
            except (smoke.Fail, smoke.ControlError, smoke.frond_run.RunError) as error:
                results[name] = {'error': str(error)}
            print(f'{device} {engine} {name}: {results[name]}', flush=True)
    finally:
        run.close()
        if session.is_dir():
            shutil.rmtree(session)
        else:
            session.unlink()
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('devices', nargs='+', choices=APPS)
    parser.add_argument('--only', nargs='+', help='only these application names, on each selected device')
    args = parser.parse_args()
    args.output.mkdir(mode=0o700, parents=True)
    results = {}
    for device in args.devices:
        session = smoke.session_path(device)
        if not session.exists():
            parser.error(f'missing {session}; run tests/smoke.py sessions {device}')
        apps = [name for name in APPS[device] if not args.only or name in args.only]
        for engine in ('exact', 'fast'):
            folder = (args.output / device / engine).resolve()
            folder.mkdir(mode=0o700, parents=True)
            results[f'{device} {engine}'] = device_apps(device, engine, folder, apps)
    (args.output / 'apps.json').write_text(json.dumps(results, indent=2) + '\n')
    return any(isinstance(result, dict) for cases in results.values() for result in cases.values())


if __name__ == '__main__':
    sys.exit(main())
