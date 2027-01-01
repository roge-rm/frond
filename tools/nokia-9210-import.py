#!/usr/bin/env python3
"""Pack a Nokia 9210 or 9210i DCT-L core and language update into a Frond NOR image."""

import argparse
import os
from pathlib import Path
import re
import struct
from tempfile import NamedTemporaryFile

STRIDE = 0x1000000
AUX = 0x8000000

# NOR banks start 16 MiB apart. Write spans use exclusive ends. Check the
# auxiliary flash records too, even though Frond starts with an empty drive C.
LAYOUTS = {
    "9210": (b"RAE-3", 0x400000, 0x23D0000,
             [(0, 0x400000), (0x1000000, 0x1400000), (0x2000000, 0x23E0200),
              (0x824DE00, 0x841DF00)],
             [(0x2060000, 0x2190000), (0x23D0000, 0x23E0200),
              (AUX, 0x824DE00), (0x841DF00, 0x8420000)]),
    "9210i": (b"RAE-5", 0x800000, 0x17D0000,
              [(0, 0x800000), (0x1000000, 0x17E0500)],
              [(0x13A0000, 0x1590000), (0x17D0000, 0x17E0500)]),
}


def records(path, expected, erases, language=None):
    limit = 20 << 20
    with path.open("rb") as stream:
        blob = stream.read(limit + 1)
    if not 9 <= len(blob) <= limit or blob[0] != 0xA2:
        raise ValueError(f"{path}: invalid DCT-L update size or signature")
    size, count = struct.unpack_from(">II", blob, 1)
    pos, end = 9, 5 + size
    if not pos <= end <= len(blob):
        raise ValueError(f"{path}: invalid header size")
    tags = {}
    for _ in range(count):
        if pos + 2 > end:
            raise ValueError(f"{path}: missing header tag")
        tag, length = blob[pos:pos + 2]
        pos += 2
        if pos + length > end or tag in tags:
            raise ValueError(f"{path}: invalid header tag")
        tags[tag] = blob[pos:pos + length]
        pos += length
    if pos != end or tags.get(0xC2) != b"DCTL\0" or tags.get(0xC3) != b"LINDA ALGORITHM\0":
        raise ValueError(f"{path}: expected a Linda update")
    if tags.get(0xC8) != b"".join(struct.pack(">II", *span) for span in erases):
        raise ValueError(f"{path}: wrong model or erase layout")

    writes = []
    while pos < len(blob):
        kind = blob[pos]
        length = {0x14: 10, 0x19: 14}.get(kind)
        if not length or len(writes) >= 65536:
            raise ValueError(f"{path}: invalid record at {pos:#x}")
        header = blob[pos:pos + length]
        if len(header) != length or sum(header[1:]) % 256 != 255:
            raise ValueError(f"{path}: invalid record header at {pos:#x}")
        count = int.from_bytes(header[-4:-1], "big")
        pos += length
        data = blob[pos:pos + count]
        if not count or len(data) != count or (sum(data) + header[-5]) % 256:
            raise ValueError(f"{path}: damaged record at {pos:#x}")
        pos += count
        if kind == 0x14:
            writes.append((int.from_bytes(header[1:5], "big"), data))
        else:
            if count % 2:
                raise ValueError(f"{path}: incomplete interleaved pair")
            for lane, address in enumerate(struct.unpack_from(">II", header, 1)):
                writes.append((address, data[lane::2]))

    spans = []
    for address, data in sorted(writes, key=lambda pair: pair[0]):
        end = address + len(data)
        if spans and spans[-1][1] == address:
            spans[-1] = spans[-1][0], end
        else:
            spans.append((address, end))
    # The language table ends with a partial 8 KiB record, padded to 256 bytes.
    if language is not None:
        for i, (address, end) in enumerate(spans):
            if address == language and expected[1][1] <= end < language + 0x12000 and end % 256 == 0:
                spans[i] = expected[1]
    if spans != expected:
        raise ValueError(f"{path}: incomplete or unsupported flash layout")
    return writes


def pack(model, core, ppm):
    product, bank_size, language, core_spans, ppm_spans = LAYOUTS[model]
    erase = [(0, language + 0x27FFF)]
    if model == "9210":
        erase.append((AUX, 0x841FFFF))
    start, end = ppm_spans[0]
    language_erase = [(start, end - 1), (language, language + 0x1FFFF)]
    image = bytearray(b"\xff") * ((language // STRIDE + 1) * bank_size)

    def apply(writes):
        for address, data in writes:
            if address >= AUX:
                continue
            bank, offset = divmod(address, STRIDE)
            dest = bank * bank_size + offset
            image[dest:dest + len(data)] = data

    apply(records(core, core_spans, erase))
    version = re.match(rb"V \d\d\.\d\d\n\d\d-\d\d-\d\d\n" + product + rb"\n", image[90:128])
    if image[3] != 0xEA or not version:
        raise ValueError(f"{core}: invalid reset branch or model")
    apply(records(ppm, ppm_spans, language_erase, language))
    if not image.startswith(b"\0MPP" + version.group(), len(image) - 0x30000):
        raise ValueError("The language pack must match the core model, version and date.")
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", choices=LAYOUTS)
    parser.add_argument("core", type=Path)
    parser.add_argument("ppm", type=Path)
    parser.add_argument("output", type=Path, help="new packed NOR file")
    args = parser.parse_args()
    try:
        image = pack(args.model, args.core, args.ppm)
        # Publish the complete private file only if the destination is still free.
        with NamedTemporaryFile(dir=args.output.parent) as temp:
            temp.write(image)
            temp.flush()
            os.link(temp.name, args.output)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
