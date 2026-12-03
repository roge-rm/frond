#!/usr/bin/env python3
"""Extract checked boot pieces from a Palm Treo 650 updater."""

import argparse
from hashlib import md5
from io import BytesIO
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
from zipfile import BadZipFile, ZipFile


BOOT_PIECES = (
    "ipl-evt", "ipl-dvt", "ipl-cvt1", "ipl-cvt2", "spl",
    "htc-tpl.zip", "palmos-tpl.zip", "palmos.zip",
)
PALMOS_PARTS = tuple(f"palmos.zip.{suffix}" for suffix in "abcd")
PDB_NAMES = (
    tuple(f"Treo650-{piece}.pdb" for piece in BOOT_PIECES[:-1] + PALMOS_PARTS)
    + tuple(f"Treo650-{piece}.md5.pdb" for piece in BOOT_PIECES)
)
RADIO_FILES = {
    "Ace_Update": (
        "FirmwareStackRel.pdb", "FirmwarePatch.pdb", "FirmwarePatch2.pdb",
        "FirmwareParamInd.pdb", "FirmwareFlasher.pdb",
    ),
    "AceUpdate": ("CDMAFirmwareUpdaterApp_Device.prc",),
}
MAX_UPDATER_SIZE = 32 * 1024 * 1024
MAX_DATABASE_SIZE = 4 * 1024 * 1024
MAX_ROM_SIZE = 32 * 1024 * 1024


def run_tool(program, *args, limit):
    try:
        with subprocess.Popen(
            [program, *args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
        ) as process:
            output = process.stdout.read(limit + 1)
            if len(output) > limit:
                process.kill()
                raise ValueError(f"{program} output exceeds the expected size")
            if process.wait():
                raise ValueError(f"{program} could not read the Treo 650 updater")
            return output
    except FileNotFoundError as error:
        raise ValueError(f"Install {program} to read a Treo 650 updater.") from error


def read_updater(path):
    with path.open("rb") as source:
        data = source.read(MAX_UPDATER_SIZE + 1)
    if len(data) > MAX_UPDATER_SIZE:
        raise ValueError("Updater exceeds the expected size")
    if data.startswith(b"MZ"):
        return data
    if not data.startswith(b"PK\x03\x04"):
        raise ValueError("Expected a Palm Treo 650 updater EXE or ZIP")
    with ZipFile(BytesIO(data)) as archive:
        members = [
            member for member in archive.infolist()
            if member.filename.lower().endswith(".exe") and not member.is_dir()
        ]
        if len(members) != 1 or members[0].file_size > MAX_UPDATER_SIZE:
            raise ValueError("Expected one Treo 650 updater EXE in the ZIP")
        with archive.open(members[0]) as source:
            updater = source.read(MAX_UPDATER_SIZE + 1)
        if len(updater) > MAX_UPDATER_SIZE or not updater.startswith(b"MZ"):
            raise ValueError("Invalid Treo 650 updater EXE")
        return updater


def extract_databases(path, staging):
    updater = staging / "updater.exe"
    updater.write_bytes(read_updater(path))
    for name in ("data1.cab", "data1.hdr", "data2.cab"):
        data = run_tool("7z", "x", "-so", "--", str(updater), f"/Disk1/{name}",
                        limit=MAX_UPDATER_SIZE)
        if not data:
            raise ValueError(f"Updater is missing {name}")
        (staging / name).write_bytes(data)

    cabinet = str(staging / "data1.cab")
    groups = run_tool("unshield", "g", cabinet, limit=65536).splitlines()
    group_names = {line.strip() for line in groups}
    matched = [group for group in RADIO_FILES if group.encode() in group_names]
    if len(matched) != 1:
        raise ValueError("Updater is missing a recognised Treo 650 file group")
    group = matched[0]
    filenames = PDB_NAMES + RADIO_FILES[group]

    listing = run_tool("unshield", "-j", "-g", group, "l", cabinet, limit=65536)
    expected = {name.encode() for name in filenames}
    sizes = {}
    for line in listing.splitlines():
        match = re.fullmatch(rb"\s*(\d+)\s+" + group.encode() + rb"\\(.+)", line)
        if match is None or match[2] not in expected:
            continue
        name, size = match[2], int(match[1])
        if name in sizes or not 0 < size <= MAX_DATABASE_SIZE:
            raise ValueError("Unexpected Treo 650 cabinet member size")
        sizes[name] = size
    if sizes.keys() != expected:
        raise ValueError("Updater is missing a Treo 650 database")

    run_tool("unshield", "-j", "-g", group, "-d", str(staging), "x", cabinet,
             *filenames, limit=65536)
    databases = {}
    for name in filenames:
        database = staging / group / name
        if database.stat().st_size != sizes[name.encode()]:
            raise ValueError(f"Wrong size for {name}")
        databases[name] = database.read_bytes()
    return group, databases


def dblk_contents(data, name):
    if len(data) < 78 or data[33] & 1 or data[60:68] != b"datahROM":
        raise ValueError(f"Invalid Treo 650 database {name}")
    count = struct.unpack_from(">H", data, 76)[0]
    table_end = 78 + 8 * count
    if not count or table_end > len(data):
        raise ValueError(f"Invalid record table in {name}")
    offsets = [struct.unpack_from(">I", data, offset)[0] for offset in range(78, table_end, 8)]
    if offsets[0] < table_end:
        raise ValueError(f"Invalid record offset in {name}")

    contents = bytearray()
    for start, end in zip(offsets, offsets[1:] + [len(data)]):
        if end > len(data) or end - start < 8 or data[start:start + 4] != b"DBLK":
            raise ValueError(f"Invalid DBLK record in {name}")
        length = struct.unpack_from(">I", data, start + 4)[0]
        if length != end - start - 8:
            raise ValueError(f"Invalid DBLK length in {name}")
        contents.extend(data[start + 8:end])
    return bytes(contents)


def assemble_boot_pieces(databases):
    def read_piece(piece):
        name = f"Treo650-{piece}.pdb"
        return dblk_contents(databases[name], name)

    pieces = {}
    for piece in BOOT_PIECES:
        name = f"ace-{piece}"
        if piece == "palmos.zip":
            split = b"".join(map(read_piece, PALMOS_PARTS))
            header = re.fullmatch(rb"HACKSPLIT:04:(\d{8})", split[:21])
            data = split[32:]
            if header is None or split[21:22] != b"\0" or int(header[1]) != len(data):
                raise ValueError("Invalid HACKSPLIT header in Palm OS archive")
        else:
            data = read_piece(piece)
        checksum = read_piece(f"{piece}.md5")
        match = re.fullmatch(rb"([0-9a-fA-F]{32}) [ *][^\r\n]+\r?\n?", checksum)
        if match is None or md5(data, usedforsecurity=False).hexdigest().encode() != match[1].lower():
            raise ValueError(f"MD5 mismatch for {name}")
        pieces[name] = data

    if any(len(pieces[f"ace-{piece}"]) != 2048 for piece in BOOT_PIECES[:4]):
        raise ValueError("Expected 2 KiB IPL pieces")
    if len(pieces["ace-spl"]) != 256 * 1024:
        raise ValueError("Expected a 256 KiB SPL")
    return pieces


def check_zip(data, name, required):
    with ZipFile(BytesIO(data)) as archive:
        members = archive.infolist()
        names = {member.filename for member in members}
        if (
            len(names) != len(members)
            or not required <= names
            or any(member.is_dir() or Path(member.filename).name != member.filename
                   or "\\" in member.filename or member.filename in (".", "..") for member in members)
            or sum(member.file_size for member in members) > MAX_ROM_SIZE
        ):
            raise ValueError(f"Invalid contents in {name}")
        if archive.testzip() is not None:
            raise ValueError(f"Corrupt member in {name}")


def import_updater(path: Path) -> dict[str, bytes]:
    with tempfile.TemporaryDirectory(prefix="frond-treo650-") as directory:
        group, databases = extract_databases(path, Path(directory))

    pieces = assemble_boot_pieces(databases)
    for name, required in (
        ("ace-htc-tpl.zip", {"boot.conf", "eboot.nb0"}),
        ("ace-palmos-tpl.zip", {"boot.conf", "tpl.bin"}),
        ("ace-palmos.zip", {"boot.conf", "System.bprc", "DALAcDc_Device.prc"}),
    ):
        check_zip(pieces[name], name, required)
    pieces["ace-ipl"] = pieces["ace-ipl-cvt2"]
    return pieces | {name: databases[name] for name in RADIO_FILES[group]}


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
        epilog="Uses 7z and unshield to read the installer archives.",
    )
    parser.add_argument("updater", type=Path, help="Palm updater EXE or ZIP")
    parser.add_argument("output", type=Path, help="new directory for extracted firmware")
    args = parser.parse_args()

    try:
        pieces = import_updater(args.updater)
        args.output.mkdir(mode=0o700)
        try:
            for name, data in pieces.items():
                (args.output / name).write_bytes(data)
        except OSError:
            shutil.rmtree(args.output)
            raise
    except (OSError, ValueError, BadZipFile, NotImplementedError, RuntimeError) as error:
        parser.exit(1, f"treo650-import: {error}\n")


if __name__ == "__main__":
    main()
