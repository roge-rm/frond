#!/usr/bin/env python3
"""Build a staged upstream 68k ROM from a raw dump or the matching Sony archive."""
import argparse
from pathlib import Path
from zipfile import BadZipFile, ZipFile


MIB = 1024 * 1024
MIRRORED = {"i705": 16 * MIB, "t615c": 8 * MIB, "t625c": 8 * MIB,
            "n710c": 8 * MIB, "handera-330c": 8 * MIB}
ARCHIVES = {
    "n610c": ("Sony Clie 320x320/ROMs/Sony_N610c.rom", 8 * MIB),
    "t615c": ("Sony Clie 320x320/ROMs/Sony_T615c.rom", 8 * MIB),
    "n770c": ("palm/programs/Msfiles/EU413.rom", 0x3D8000),
}
HALS = {
    "i705": b"palmskyw",
    "t615c": b"sonymdna",
    "t625c": b"sonymdna",
    "handera-330c": b"trgptrg3",
    "n610c": b"sonyystn",
    "t650c": b"sonynpls",
    "n770c": b"sonyysmt",
}
SONY_MODELS = {
    "t615c": b"\xb8\x2c\x9c\x91",
    "t625c": b"\xb8\x3c\xef\x11",
    "t650c": b"\xb9\x07\x20\x21",
}
MODELS = (*MIRRORED, "n610c", "n770c", "trgpro", "t650c")


def read_input(path, model):
    with path.open("rb") as file:
        if file.read(4) == b"PK\x03\x04":
            if model not in ARCHIVES:
                raise ValueError("This model needs a raw ROM dump.")
            member, length = ARCHIVES[model]
            file.seek(0)
            with ZipFile(file) as archive:
                entries = [entry for entry in archive.infolist() if entry.filename == member]
                if len(entries) != 1 or entries[0].file_size != length:
                    raise ValueError("The archive has no matching ROM.")
                return archive.read(entries[0])
        file.seek(0)
        data = file.read(16 * MIB + 1)
        if len(data) > 16 * MIB:
            raise ValueError("The dump is larger than 16 MiB.")
        return data


def is_card(data, offset=0):
    return (data[offset + 8:offset + 12] == b"\xfe\xed\xbe\xef" and
            data[offset + 16:offset + 25] == b"PalmCard\0")


def make_rom(data, model):
    if model == "t650c" and len(data) == 8 * MIB and not is_card(data):
        swapped = bytearray(len(data))
        swapped[::2], swapped[1::2] = data[1::2], data[::2]
        data = bytes(swapped)
    if not is_card(data):
        raise ValueError("The dump has no Palm card header.")

    hal = HALS.get(model)
    if hal is not None and (data[12:14] != b"\x00\x05" or data[0x7e:0x86] != hal):
        raise ValueError("The card header does not match the chosen model.")
    if model in SONY_MODELS and data[0x52:0x56] != SONY_MODELS[model]:
        raise ValueError("The card build does not match the chosen model.")

    if model == "n710c" and (data[12:16] != b"\0\x04\0\x20" or not is_card(data, 0x8000) or
                             data[0x807e:0x8086] != b"sonyysmt"):
        raise ValueError("The dump is missing the N710C card layout.")

    if model in MIRRORED and len(data) == MIRRORED[model]:
        first = data[:4 * MIB]
        if first * (len(data) // len(first)) != data:
            raise ValueError("The ROM mirrors differ.")
        data = first

    if model == "n610c":
        # The parameter area sits between the two checksummed cards. Match the empty N600C tokens.
        if len(data) not in (0x360000, 8 * MIB) or data[0x64:0x68] != b"\x10\x00\x60\x00" or data[0x6000:0x6006] != b"snum\0\x0c":
            raise ValueError("The dump is missing the N600C/N610C token layout.")
        if data[0x6012:0x602e] != b"\xff" * 28 and (data[0x6012:0x6018] != b"time\0\x08" or
                                                      data[0x6020:0x6026] != b"sony\0\x08"):
            raise ValueError("Unexpected N610C parameter tokens.")
        return data[:0x6006] + b"\xff" * 40 + data[0x602e:0x360000]

    if model == "trgpro":
        if len(data) not in (0x2475b4, 0x250000) or data[14:16] != b"\0\x20" or not is_card(data, 0x8000) or data[0x8030:0x803d] != b"TRG Products\0":
            raise ValueError("The dump is missing the TRGpro card layout.")
        return data.ljust(0x250000, b"\xff")

    length = 4 * MIB if model in MIRRORED else {"n770c": 0x3D8000, "t650c": 8 * MIB}[model]
    if len(data) != length:
        raise ValueError("The dump has an unexpected length.")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", choices=MODELS)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        rom = make_rom(read_input(args.source, args.model), args.model)
        with args.output.open("xb") as output:
            output.write(rom)
    except (OSError, ValueError, BadZipFile) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
