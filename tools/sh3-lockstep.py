#!/usr/bin/env python3
"""Compare the SH-3 probe with a local reference headless build.

--gdb-steps uses the stock GDB stub for a prefix without peripheral accesses.
The default streams boundary registers and peripheral accesses through the private
oracle trace hook. That hook stops on the first accepted external interrupt.
The trace format is below and in tests/sh3-oracle-probe.cpp. Keep the oracle
source, private ROM and any traces outside version control.
"""
import argparse
import contextlib
import os
from pathlib import Path
import socket
import struct
import subprocess
import time

# Each record holds little-endian 32-bit words. A boundary starts with kind 1,
# the interrupt event and its priority, then R0–R15, the inactive bank and
# PC, PR, GBR, VBR, MACH, MACL, SR, SSR, SPC. Each I/O record starts with 2
# (read) or 3 (write), then the address, byte width, value and success flag.
HEADER = b"SH3LOCK1"
BOUNDARY = struct.Struct("<36I")
GDB_REGISTERS = struct.Struct("<59I")


class Remote:
    """GDB remote packets over a localhost socket."""

    def __init__(self, connection):
        connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.connection = connection
        self.stream = connection.makefile("rb")
        self.acks = True

    def close(self):
        self.stream.close()

    def command(self, data):
        self.connection.sendall(b"$" + data + b"#" + f"{sum(data) & 255:02x}".encode())
        if self.acks and self.stream.read(1) != b"+":
            raise ValueError("oracle did not acknowledge the GDB request")
        while True:
            start = self.stream.read(1)
            if start != b"$":
                raise ValueError(f"expected a GDB packet, got {start!r}")
            reply = bytearray()
            while (byte := self.stream.read(1)) != b"#":
                if not byte:
                    raise ValueError("truncated GDB reply")
                reply.extend(byte)
            checksum = self.stream.read(2)
            if checksum != f"{sum(reply) & 255:02x}".encode():
                raise ValueError("bad GDB packet checksum")
            if self.acks:
                self.connection.sendall(b"+")
            if reply.startswith(b"O") and reply != b"OK":
                continue  # GDB console output between a request and its reply.
            return bytes(reply)

    def state(self):
        packet = self.command(b"g")
        registers = GDB_REGISTERS.unpack(bytes.fromhex(packet.decode("ascii")))
        bank = registers[43:51] if registers[22] & 0x20000000 else registers[51:59]
        return registers[:16] + bank + registers[16:23] + registers[41:43]

    def no_ack(self):
        features = self.command(b"qSupported")
        if b"QStartNoAckMode+" in features:
            if self.command(b"QStartNoAckMode") != b"OK":
                raise ValueError("oracle rejected GDB no-ack mode")
            self.acks = False


def connect(oracle, port):
    deadline = time.monotonic() + 5
    while oracle.poll() is None and time.monotonic() < deadline:
        try:
            return socket.create_connection(("127.0.0.1", port), timeout=5)
        except ConnectionRefusedError:
            time.sleep(0.02)
    raise ValueError("oracle GDB stub did not start")


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def gdb_prefix(command, probe_command, steps):
    with socket.socket() as address:
        address.bind(("127.0.0.1", 0))
        port = address.getsockname()[1]
    with subprocess.Popen([*command, f"--gdb={port}"]) as oracle:
        try:
            with connect(oracle, port) as connection, contextlib.closing(Remote(connection)) as remote:
                remote.no_ack()
                with subprocess.Popen([*probe_command, "--register-check-only"],
                                      stdin=subprocess.PIPE, bufsize=0) as probe:
                    try:
                        probe.stdin.write(HEADER)
                        probe.stdin.write(BOUNDARY.pack(1, 0, 0, *remote.state()))
                        for _ in range(steps):
                            reply = remote.command(b"s")
                            if not reply.startswith((b"S05", b"T05")):
                                raise ValueError(f"oracle step ended with {reply!r}")
                            probe.stdin.write(BOUNDARY.pack(1, 0, 0, *remote.state()))
                        probe.stdin.close()
                    except BrokenPipeError:
                        pass
                    finally:
                        if not probe.stdin.closed:
                            probe.stdin.close()
                    return probe.wait()
        finally:
            stop(oracle)


def first_interrupt(command, probe_command):
    env = {**os.environ, "FROND_SH3_ORACLE_TRACE": "1"}
    with subprocess.Popen(command, stdout=subprocess.PIPE, env=env) as oracle:
        try:
            with subprocess.Popen(probe_command, stdin=oracle.stdout) as probe:
                oracle.stdout.close()
                result = probe.wait()
            return result or oracle.wait(timeout=5)
        finally:
            stop(oracle)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--oracle", type=Path, required=True, help="headless reference binary")
    parser.add_argument("--probe", type=Path, required=True, help="Frond SH-3 probe binary")
    parser.add_argument("--rom", type=Path, required=True, help="private HP CE 2.0 ROM")
    parser.add_argument("--gdb-steps", type=int, help="check this many stock GDB single steps after reset")
    args = parser.parse_args()
    if args.gdb_steps is not None and args.gdb_steps <= 0:
        parser.error("--gdb-steps needs a positive count")

    command = [str(args.oracle.resolve()), str(args.rom.resolve()), "--memory=8",
               "--seconds=2"]
    probe = [str(args.probe.resolve()), str(args.rom.resolve())]
    try:
        if args.gdb_steps is not None:
            return gdb_prefix(command, probe, args.gdb_steps)
        return first_interrupt(command, probe)
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    raise SystemExit(main())
