#!/usr/bin/env python3
"""Build a Palm VII or VII EZ ROM from the Palm OS 3.2 updater."""
import argparse
from binascii import crc_hqx
from pathlib import Path
from struct import unpack_from


CARD_OFFSETS = {
    "vii": (0x42160, 0x4BA3C, 0x0010),
    "vii-ez": (0x46160, 0x23BA3C, 0x0020),
}


def read_card(updater, offset, size, version, flags):
    card = updater[offset:offset + size]
    if len(card) != size:
        raise ValueError("The updater is cut short.")

    signature, card_version, card_flags = unpack_from(">IHH", card, 8)
    checksum_size, expected_checksum = unpack_from(">IH", card, 0x6C)
    if (signature, card_version, card_flags, checksum_size) != (
        0xFEEDBEEF, version, flags, size
    ):
        raise ValueError("Unexpected card header in the updater.")

    checksum = crc_hqx(card[0x72:], crc_hqx(card[:0x70], 0))
    if checksum != expected_checksum:
        raise ValueError("A ROM card has an invalid checksum.")
    return card


def make_rom(updater, model):
    small_offset, big_offset, flags = CARD_OFFSETS[model]
    small = read_card(updater, small_offset, 0x4000, 4, flags)
    big = read_card(updater, big_offset, 0x1F0000, 3, flags)
    return small + b"\xff" * (0x10000 - len(small)) + big


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", choices=CARD_OFFSETS)
    parser.add_argument("updater", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        rom = make_rom(args.updater.read_bytes(), args.model)
        with args.output.open("xb") as output:
            output.write(rom)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
