#!/usr/bin/env python3
"""Build Frond's VisorPhone and SpringPort Wireless Springboard ROMs."""
import argparse
from binascii import crc_hqx
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory

CARD_ID_BASE = 0x08000000
CARD_SIZE = 128 * 1024
HEAP_OFFSET = 0x212
PARAMS_OFFSET = CARD_SIZE - 0x100


def add_setup_database(prc, add_chunk):
    count = struct.unpack_from(">H", prc, 76)[0]
    directory_end = 78 + 10 * count
    header = bytearray(prc[:directory_end])
    header[36:48] = bytes(12)
    attributes = struct.unpack_from(">H", header, 32)[0]
    struct.pack_into(">H", header, 32, attributes | 0x142)
    header[60:68] = b"HsSUHsCd"
    offsets = [struct.unpack_from(">I", header, i + 6)[0]
               for i in range(78, directory_end, 10)]
    sorted_offsets = sorted(offsets)
    end_by_offset = dict(zip(sorted_offsets, sorted_offsets[1:] + [len(prc)]))
    for index, offset in enumerate(offsets):
        resource = add_chunk(prc[offset:end_by_offset[offset]], 2)
        struct.pack_into(">I", header, 84 + 10 * index, resource)
    return add_chunk(header, 1)


def springboard_image(name, setup):
    image = bytearray(CARD_SIZE)
    next_chunk = HEAP_OFFSET + 16

    def add_chunk(data, owner):
        nonlocal next_chunk
        adjustment = len(data) & 1
        size = 8 + len(data) + adjustment
        start = next_chunk
        struct.pack_into(">II", image, start, (adjustment << 24) | size, (0xf0 | owner) << 24)
        image[start + 8:start + 8 + len(data)] = data
        next_chunk += size
        return CARD_ID_BASE + start + 8

    setup_id = add_setup_database(setup, add_chunk)
    directory = add_chunk(struct.pack(">IHI", 0, 1, setup_id), 1)
    if next_chunk + 12 > PARAMS_OFFSET:
        raise ValueError("Applications exceed Springboard ROM capacity")
    struct.pack_into(">HII", image, HEAP_OFFSET, 0x4001, PARAMS_OFFSET - HEAP_OFFSET,
                     (next_chunk - HEAP_OFFSET) // 2)
    struct.pack_into(">II", image, next_chunk, 0x80000000 | (PARAMS_OFFSET - next_chunk - 4),
                     (PARAMS_OFFSET - next_chunk - 4) // 2)
    image[PARAMS_OFFSET:] = b"\xff" * 0x100
    image[PARAMS_OFFSET:PARAMS_OFFSET + 10] = b"HsAT\0\x03120\xff"

    struct.pack_into(">IIIHH32s32sH", image, 0, 0x3000, 0, 0xfeedbeef, 3, 0x20,
                     name.encode("ascii"), b"Frond", 0x100)
    struct.pack_into(">I", image, 0x58, CARD_ID_BASE + 0x200)
    struct.pack_into(">III", image, 0x64, CARD_ID_BASE + PARAMS_OFFSET, 0xc08000, 0x1000)
    struct.pack_into(">IHH32s", image, 0x100, 0xfeedface, 1, 0, b"ROM Store")
    struct.pack_into(">IIII", image, 0x130, CARD_ID_BASE + 0x208, 0, 0, directory)
    struct.pack_into(">HI", image, 0x208, 1, CARD_ID_BASE + HEAP_OFFSET)
    struct.pack_into(">H", image, 0x70, crc_hqx(image[0x72:0x1000], crc_hqx(image[:0x70], 0)))
    return image


def compile_app(source, sdk, output, name, creator, defines, resources=()):
    obj = output.with_suffix(".o")
    program = output.with_suffix("")
    definition = output.with_suffix(".def")
    definition.write_text(f'application {{ "{name}" {creator} }}\n')
    includes = [sdk / "include", *sorted(p for p in (sdk / "include").rglob("*") if p.is_dir())]
    subprocess.run(["m68k-palmos-gcc", "-O2", "-Wall", "-Wno-unknown-pragmas",
                    *(f"-I{path}" for path in includes), *defines, "-c", source, "-o", obj], check=True)
    subprocess.run(["m68k-palmos-gcc", f"-L{sdk / 'lib/m68k-palmos-coff'}", obj, "-o", program], check=True)
    subprocess.run(["build-prc", "-o", output, definition, program, *resources], check=True)
    prc = bytearray(output.read_bytes())
    prc[36:48] = bytes(12)
    output.write_bytes(prc)
    return prc


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, default=Path.home() / "Projects/palm/palm-os-sdk/sdk-5r3")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    source = Path(__file__).with_name("network-card.c")
    for stem, title, creator, defines in (
        ("visorphone", "Frond VisorPhone", "FvPh", ["-DVISOR_PHONE"]),
        ("springport-wireless", "Frond SpringPort Wireless", "FsWi", []),
    ):
        with TemporaryDirectory(prefix="build-", dir=args.output) as work:
            work = Path(work)
            app = compile_app(source, args.sdk, work / f"{stem}.prc", title, creator, defines)
            resource = work / "FApp03e8.bin"
            resource.write_bytes(app)
            setup = compile_app(source, args.sdk, work / f"{stem}-setup.prc", title + " S",
                                creator, defines + ["-DCARD_SETUP"], [resource])
        (args.output / f"{stem}.rom").write_bytes(springboard_image(title, setup))


if __name__ == "__main__":
    main()
