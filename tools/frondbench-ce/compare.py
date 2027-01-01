#!/usr/bin/env python3
"""Compares two FrondBench results files test by test, the biggest differences first.

The ratio is the second file's speed over the first's: 2.00 means the second is twice as fast. Works for any two devices
and FrondBench versions. A test whose work changed between versions, or that did other work on one of the devices, is
listed apart with no ratio. The format is described in bench.h.

A Palm without a card saves its results in Memos called FrondBench-part. Give the folder they were saved to as text files,
one text file with all of them pasted in, or a copy of MemoDB.pdb. With more than one run in there the newest is read.
"""
import argparse
import math
import re
import signal
import struct
import sys
from pathlib import Path

FORMAT = 1


class Bad(Exception):
    pass


def text_of(path):
    """The results as text, with the parts from Palm Memos put back together."""
    path = Path(path)
    if path.is_dir():
        text = '\n'.join(p.read_text(encoding='ascii', errors='replace') for p in sorted(path.glob('*.txt')))
    else:
        data = path.read_bytes()
        if path.suffix.lower() == '.pdb' and len(data) > 78:
            count = struct.unpack_from('>H', data, 76)[0]
            at = [struct.unpack_from('>I', data, 78 + 8 * i)[0] for i in range(count)] + [len(data)]
            data = b'\n'.join(data[a:b].split(b'\0')[0] for a, b in zip(at, at[1:]))
        text = data.decode('ascii', errors='replace')
    text = '\n'.join(text.splitlines())
    pieces = re.split(r'^"?FrondBench-part (\d+) of (\d+) (\S+)[ \t]*$', text, flags=re.M)
    if len(pieces) == 1:
        return text
    runs = {}
    for number, count, stamp, body in zip(*[iter(pieces[1:])] * 4):
        # What follows a part's last line is another Memo or the program it was pasted from.
        kept = []
        for line in body.strip('\n').split('\n'):
            if line and line.split(' ')[0] not in ('FrondBench-results', 'info', 'test', 'value', 'skip', 'end'):
                break
            kept.append(line.rstrip('"'))
        runs.setdefault(stamp, (int(count), {}))[1][int(number)] = '\n'.join(kept)
    stamp = max(runs)
    count, parts = runs[stamp]
    missing = [str(n) for n in range(1, count + 1) if n not in parts]
    if missing:
        raise Bad(f'{path}: part {", ".join(missing)} of {count} is missing from the run of {stamp}')
    return '\n'.join(parts[n] for n in range(1, count + 1))


def read(path):
    """Returns (info, results, how it ended). A result is a dict by name."""
    lines = text_of(path).splitlines()
    head = lines[0].split() if lines else []
    if len(head) != 2 or head[0] != 'FrondBench-results' or not head[1].isdigit():
        raise Bad(f'{path}: not a FrondBench results file')
    if int(head[1]) != FORMAT:
        raise Bad(f'{path}: results format {head[1]}, this script reads {FORMAT}')
    info, results, end = {}, {}, 'cut off'
    for number, line in enumerate(lines[1:], 2):
        kind, _, rest = line.partition(' ')
        try:
            if kind == 'info':
                key, _, text = rest.partition(' ')
                info[key] = text.strip()
            elif kind == 'end':
                end = rest.strip()
            elif kind == 'skip':
                name, version, cpu, why = rest.split(' ', 3)
                results.setdefault(name, dict(kind=kind, version=int(version), cpu=cpu, why=why))
            elif kind == 'test':
                name, version, cpu, work, unit, passes, low, mid, high, rate, each, given = rest.split()
                low, mid, high, work = int(low), int(mid), int(high), int(work)
                if name in results and results[name]['kind'] != 'skip':
                    raise ValueError('the same test twice')
                if work <= 0 or mid <= 0:
                    raise ValueError('no work or no time')
                results[name] = dict(kind=kind, version=int(version), cpu=cpu, unit=unit, given=given,
                                     amount=mid * 1000 / work, spread=(high - low) / mid, passes=int(passes))
            elif kind == 'value':
                name, version, cpu, low, mid, high, unit, given = rest.split()
                low, mid, high = int(low), int(mid), int(high)
                if name in results and results[name]['kind'] != 'skip':
                    raise ValueError('the same value twice')
                results[name] = dict(kind=kind, version=int(version), cpu=cpu, unit=unit, given=given,
                                     amount=mid, spread=(high - low) / mid if mid else 0)
            elif line.strip():
                raise ValueError('an unknown kind of line')
        except ValueError as error:
            raise Bad(f'{path}, line {number}: {error}') from None
    return info, results, end


def amount(r):
    if r['kind'] == 'value':
        return f"{r['amount']} {r['unit']}"
    ns = r['amount']
    return f'{ns / 1e6:.3f} ms' if ns >= 1e6 else f'{ns / 1e3:.2f} us' if ns >= 1e4 else f'{ns:.2f} ns'


def why_not(a, b):
    """Why two results can't be set side by side, or None."""
    if a['version'] != b['version']:
        return f"the test changed, version {a['version']} and {b['version']}"
    if 'skip' in (a['kind'], b['kind']):
        return 'skipped: ' + '; '.join(dict.fromkeys(r['why'] for r in (a, b) if r['kind'] == 'skip'))
    if a['kind'] != b['kind'] or a['unit'] != b['unit']:
        return f"other units, {a['unit']} and {b['unit']}"
    if a['given'] != b['given']:
        return f"other work, {a['given']} and {b['given']} ({amount(a)} and {amount(b)})"
    if not a['amount'] or not b['amount']:
        return 'a value is 0'
    return None


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('first', help='usually the real device')
    p.add_argument('second', help='usually Frond')
    p.add_argument('--only', metavar='START', help='tests whose name starts with this')
    p.add_argument('--min', type=float, default=0, metavar='PERCENT', help='leave out differences smaller than this')
    p.add_argument('--noise', type=float, default=10, metavar='PERCENT', help='mark tests whose passes spread more (default 10)')
    p.add_argument('--fail-over', type=float, metavar='PERCENT', help='exit 1 when any test differs by more')
    args = p.parse_args()
    try:
        files = [read(args.first), read(args.second)]
    except (Bad, OSError) as error:
        print(error, file=sys.stderr)
        return 2
    for path, (info, results, end) in zip((args.first, args.second), files):
        print(f'{path}\n  {info.get("device", "unnamed device")}, {info.get("system", "")} {info.get("os", "")}, '
              f'{info.get("program", "")}, {end}')
    first, second = files
    for key in sorted(set(first[0]) | set(second[0])):
        a, b = first[0].get(key, '-'), second[0].get(key, '-')
        if a != b and not key.startswith('run.part.') and key not in ('date', 'running', 'run.seconds', 'device', 'system', 'os', 'program'):
            print(f'  {key}: {a} | {b}')
    a, b = first[1], second[1]
    compared, apart, families = [], [], False
    for name in dict.fromkeys([*a, *b]):
        if args.only and not name.startswith(args.only):
            continue
        if name not in a or name not in b:
            only = a.get(name) or b[name]
            if only['kind'] == 'skip':
                apart.append((name, f"skipped in the {'first' if name in a else 'second'}: {only['why']}"))
                continue
            apart.append((name, f"only in the {'first' if name in a else 'second'}"))
            continue
        why = why_not(a[name], b[name])
        if why:
            apart.append((name, why))
            continue
        families |= a[name]['cpu'] != b[name]['cpu']
        # A time or step is better small; everything else as a value has no better side, so it's plain second over first.
        ratio = b[name]['amount'] / a[name]['amount'] if a[name]['kind'] == 'value' else a[name]['amount'] / b[name]['amount']
        compared.append((abs(math.log(ratio)), name, ratio))
    if families:
        print('\nThe processors are of different families, so cpu tests done by the compiler also compare compilers.')
    width = max((len(name) for _, name, _ in compared), default=4)
    print(f'\n{"":{width}}  {"first":>16}  {"second":>16}   ratio')
    worst = 0
    for distance, name, ratio in sorted(compared, key=lambda row: (-row[0], row[1])):
        percent = (math.exp(distance) - 1) * 100
        worst = max(worst, percent)
        if percent < args.min:
            continue
        noisy = [which for which, r in (('first', a[name]), ('second', b[name])) if r['spread'] * 100 > args.noise]
        print(f'{name:{width}}  {amount(a[name]):>16}  {amount(b[name]):>16}  {ratio:6.2f}'
              + (f'  noisy in {" and ".join(noisy)}' if noisy else ''))
    if apart:
        print('\nNot compared')
        for name, why in apart:
            print(f'{name}: {why}')
    return 1 if args.fail_over is not None and worst > args.fail_over else 0


if __name__ == '__main__':
    if hasattr(signal, 'SIGPIPE'):
        signal.signal(signal.SIGPIPE, signal.SIG_DFL)
    sys.exit(main())
