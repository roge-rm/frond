"""Regressions for the V20 capture adapter and the V30 byte-write comparator."""

import gzip
import hashlib
import json
from pathlib import Path
import runpy
import subprocess
import sys
from tempfile import TemporaryDirectory

adapter = runpy.run_path(str(Path(__file__).resolve().parents[1] / "tools/v30-singlestep.py"))


def check_corpus():
    with TemporaryDirectory() as directory:
        path = Path(directory) / "A3.json.gz"
        data = gzip.compress(b'[{"idx":0},{"idx":1}]')
        path.write_bytes(data)
        blob = hashlib.sha1(b"blob %d\0" % len(data) + data).digest()
        manifest = hashlib.sha256(blob + b"A3.json.gz\0").hexdigest()
        adapter["verify_corpus"]([path], manifest)

        path.write_bytes(gzip.compress(b'[{"idx":0}]'))
        assert len(json.loads(gzip.decompress(path.read_bytes()))) == 1
        try:
            adapter["verify_corpus"]([path], manifest)
        except ValueError:
            return
        raise AssertionError("a truncated, valid group passed the content check")


def check_writes(runner):
    # MOV [0030], AX. Both destination bytes already hold the written value.
    regs = dict.fromkeys(adapter["REGISTERS"], 0)
    regs.update(ax=0x1234, flags=0xf002)
    initial_ram = [[0, 0xa3], [1, 0x30], [2, 0], [0x30, 0x34], [0x31, 0x12]]
    case = {
        "idx": 0,
        "initial": {"regs": regs, "ram": initial_ram, "queue": []},
        "final": {"regs": {"ip": 3}, "ram": [], "queue": []},
    }
    byte_writes = [(0x30, 0x34), (0x31, 0x12)]
    for writes, expected in [
        (byte_writes, None),
        ([], "write count"),
        (byte_writes[:1], "write count"),
        (byte_writes + byte_writes[:1], "write count"),
        (byte_writes[::-1], "write address"),
        ([(0x30, 0x56), byte_writes[1]], "write value"),
    ]:
        case["cycles"] = []
        for address, value in writes:
            case["cycles"].extend([
                [1, address, "--", "---", "---", 0, 0, "MEMW", "T1", "-", 0],
                [0, 0, "DS", "-AW", "---", 0, value, "PASV", "T3", "-", 0],
            ])
        result = subprocess.run([runner, "--single-step", "A3"],
                                input=adapter["packet"](case), capture_output=True)
        if expected is None:
            assert result.returncode == 0, result.stderr
        else:
            assert result.returncode == 1 and expected.encode() in result.stderr, result.stderr


if __name__ == "__main__":
    check_corpus()
    check_writes(sys.argv[1])
    print("V30 oracle regression checks passed")
