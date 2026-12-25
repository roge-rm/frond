#!/usr/bin/env python3
"""check-asserts.py CORE...: stop packaging if a core was built with asserts (packaging/core-build.mk leaves them out)."""

from pathlib import Path
import sys


def check(path):
    # The runners carry core/src/common/build_flags.h's text.
    data = Path(path).read_bytes()
    if b'frond-core-asserts=on' in data:
        raise SystemExit(f'{path} was built with asserts: build it with packaging/core-build.mk (CORE_NDEBUG=1)')
    if b'frond-core-asserts=off' not in data:
        raise SystemExit(f'{path} does not say whether it was built with asserts')
    print(f'{path}: built without asserts')


if __name__ == '__main__':
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    for name in sys.argv[1:]:
        check(name)
