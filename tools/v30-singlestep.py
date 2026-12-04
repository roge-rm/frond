#!/usr/bin/env python3
"""Run Daniel Balsom's SingleStepTests/v20 v1_native JSON captures.

Use v1_native from https://github.com/SingleStepTests/v20 at
6b3748f97533d606249382cad8d94b1c165ef93d. Pass its path with --corpus.
"""

import argparse
from concurrent.futures import ProcessPoolExecutor
import gzip
import hashlib
import itertools
import json
from pathlib import Path
import subprocess
import sys

REGISTERS = "ax cx dx bx sp bp si di es cs ss ds ip flags".split()
DEFAULT_CORPUS = Path("/mnt/scratch/frond/sibo-tests/v20/v1_native")
# SHA-256 over the sorted Git blob IDs (20 bytes) and NUL-terminated JSON filenames.
MANIFEST = "095685e38138418c5d9a6fa95949f7886d7ad99037f2a2c20987c42b521f29b3"


def verify_corpus(paths, manifest=MANIFEST):
    digest = hashlib.sha256()
    for path in paths:
        blob = hashlib.sha1(f"blob {path.stat().st_size}\0".encode())
        with path.open("rb") as source:
            while chunk := source.read(1024 * 1024):
                blob.update(chunk)
        digest.update(blob.digest() + path.name.encode("ascii") + b"\0")
    if digest.hexdigest() != manifest:
        raise ValueError("fixture names or file contents differ from the pinned v1_native corpus")


def captures(path):
    # One string instruction can contain thousands of bus cycles.
    # Decode one test at a time so that the largest groups fit in memory.
    decoder = json.JSONDecoder()
    with gzip.open(path, "rt", encoding="ascii") as source:
        data = source.read(65536).lstrip()
        if not data.startswith("["):
            raise ValueError(f"{path}: expected a JSON array")
        data = data[1:]
        while True:
            data = data.lstrip()
            if not data:
                data = source.read(65536)
                if not data:
                    raise ValueError(f"{path}: unterminated capture array")
                continue
            if data[0] == "]":
                return
            if data[0] == ",":
                data = data[1:]
                continue
            try:
                case, end = decoder.raw_decode(data)
            except json.JSONDecodeError:
                more = source.read(max(65536, len(data)))
                if not more:
                    raise
                data += more
                continue
            yield case
            data = data[end:]


def bus_transfers(case):
    address = None
    writes = []
    io = []
    for cycle in case["cycles"]:
        if cycle[0] & 1:
            address = cycle[1]
        # The native captures have no wait states. T3 carries the valid data.
        if cycle[8] != "T3":
            continue
        if cycle[3][1] == "A":
            if address is None:
                raise ValueError("memory write without latched address")
            writes.append((address, cycle[6]))
        if cycle[4] != "---":
            if address is None:
                raise ValueError("I/O transfer without latched address")
            io.append((int(cycle[4][0] != "R"), address & 65535, cycle[6]))
    return writes, io


def packet(case):
    initial = case["initial"]
    final = case["final"]
    registers = initial["regs"]
    expected = registers | final["regs"]
    fields = [case["idx"], *(registers[k] for k in REGISTERS), *(expected[k] for k in REGISTERS)]
    writes, transfers = bus_transfers(case)
    for rows in [initial["ram"], final["ram"], writes]:
        fields.append(len(rows))
        for address, value in rows:
            fields.extend((address, value))
    fields.extend((len(initial["queue"]), *initial["queue"]))
    fields.append(len(transfers))
    for transfer in transfers:
        fields.extend(transfer)
    return (" ".join(map(str, fields)) + "\n").encode("ascii")


def run(args, path):
    group = path.name.removesuffix(".json.gz")
    with subprocess.Popen([args.runner, "--single-step", group], stdin=subprocess.PIPE) as proc:
        count = 0
        try:
            for case in itertools.islice(captures(path), args.limit):
                proc.stdin.write(packet(case))
                count += 1
        finally:
            proc.stdin.close()
        status = proc.wait()
    if not count:
        raise ValueError(f"{path}: empty group")
    return count, status


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runner", required=True, type=Path)
    parser.add_argument("--corpus", type=Path, default=DEFAULT_CORPUS)
    parser.add_argument("--limit", type=int, help="first N captures per opcode group")
    parser.add_argument("groups", nargs="*", help="opcode groups, e.g. 0F10 F6.6")
    args = parser.parse_args()
    if args.limit is not None and args.limit < 1:
        parser.error("--limit must be positive")
    if args.groups:
        paths = [args.corpus / (name.upper() + ".json.gz") for name in args.groups]
    else:
        paths = sorted(args.corpus.glob("*.json.gz"))
        try:
            verify_corpus(paths)
        except ValueError as error:
            parser.error(f"{args.corpus}: {error}")
    total = failures = 0
    with ProcessPoolExecutor(max_workers=min(4, len(paths))) as pool:
        for count, status in pool.map(run, itertools.repeat(args), paths):
            total += count
            failures += status != 0
    print(f"{total} captures, {len(paths)} opcode groups, {failures} groups failed")
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
