#!/usr/bin/env python3
"""Run the Linux plptools daemon on a Frond dock PTY."""

import argparse
import os
from pathlib import Path
import re
import shutil
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pty', type=Path, help='Frond Serial PTY path')
    parser.add_argument('--baud', type=int, choices=(9600, 19200, 38400, 57600, 115200), default=115200,
                        help='match the guest Remote Link baud rate (default 115200)')
    parser.add_argument('--port', type=int, default=7501, help='loopback port for plpftp (default 7501)')
    args = parser.parse_args()
    if sys.platform != 'linux':
        parser.error('this helper requires Linux')
    if not 1 <= args.port <= 65535:
        parser.error('--port must be between 1 and 65535')
    try:
        tty = args.pty.resolve(strict=True)
    except OSError as error:
        parser.error(str(error))
    if not re.fullmatch(r'/dev/pts/[0-9]+', str(tty)) or not tty.is_char_device():
        parser.error('use the /dev/pts/N path shown by Frond')

    ncpd = shutil.which('ncpd') or shutil.which('ncpd', path='/usr/sbin:/sbin')
    if not ncpd:
        parser.error('install plptools to provide ncpd')
    shim = Path(__file__).resolve().parents[1] / 'out/frond-plp-pty.so'
    if not shim.is_file():
        parser.error('run make frond-plp in the Frond checkout first')
    env = dict(os.environ, FROND_PLP_PTY=str(tty), LD_PRELOAD=str(shim))
    try:
        # Keep the slave open so that a reused PTY number cannot redirect ncpd.
        slave = os.open(tty, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        try:
            os.set_inheritable(slave, True)
            command = [ncpd, '-d', '-s', f'/proc/self/fd/{slave}', '-b', str(args.baud), '-p', f'127.0.0.1:{args.port}']
            os.execve(ncpd, command, env)
        finally:
            os.close(slave)
    except OSError as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
