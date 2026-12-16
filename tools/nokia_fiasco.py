"""Read Nokia FIASCO components and encode CAL records."""

from functools import reduce
from operator import xor
import struct
import sys
import zlib


def read_sections(data, offset, count, end):
    sections = []
    for _ in range(count):
        if offset + 2 > end:
            raise ValueError("truncated FIASCO section header")
        tag, size = data[offset:offset + 2]
        offset += 2
        if offset + size > end:
            raise ValueError("truncated FIASCO section")
        sections.append((tag, bytes(data[offset:offset + size])))
        offset += size
    return sections, offset


def read_header(data):
    if len(data) < 9 or data[0] != 0xb4:
        raise ValueError("invalid FIASCO header")
    header_size, count = struct.unpack_from(">II", data, 1)
    end = header_size + 5
    if not 9 <= end <= len(data):
        raise ValueError("invalid FIASCO header length")
    headers, offset = read_sections(data, 9, count, end)
    if offset != end:
        raise ValueError("invalid FIASCO header length")
    return headers, offset


def read_images(data, offset):
    for kind, payload, metadata, _ in read_image_records(data, offset):
        yield kind, payload, metadata


def read_image_records(data, offset):
    while offset < len(data):
        if offset + 30 > len(data) or data[offset] != 0x54:
            raise ValueError("invalid FIASCO image header")
        sections = data[offset + 1]
        if not sections or data[offset + 2:offset + 7] != b"\x2e\x19\x01\x01\0":
            raise ValueError("invalid FIASCO image marker")
        checksum, kind, size = struct.unpack_from(">H12sI", data, offset + 7)
        kind = kind.rstrip(b"\0")
        metadata, header_end = read_sections(data, offset + 29, sections - 1, len(data))
        start = header_end + 1
        offset = start + size
        if not size or size % 2 or offset > len(data):
            raise ValueError("invalid FIASCO image length")
        payload = data[start:offset]
        actual = reduce(xor, payload.cast("H"), 0)
        if sys.byteorder == "big":
            actual = int.from_bytes(actual.to_bytes(2, "big"), "little")
        if actual != checksum:
            raise ValueError(f"bad FIASCO checksum for {kind!r}")
        yield kind, payload, metadata, start


def validate_zimage(kernel):
    if len(kernel) < 48:
        raise ValueError("truncated zImage header")
    magic, start, end = struct.unpack_from("<III", kernel, 0x24)
    if magic != 0x016f2818 or not 48 < end - start <= len(kernel):
        raise ValueError("invalid zImage header")


def validate_payloads(images):
    validate_zimage(images[b"kernel"])
    for name in (b"initfs", b"rootfs"):
        filesystem = images[name]
        if len(filesystem) < 12:
            raise ValueError(f"truncated {name.decode()} header")
        magic, _, length, crc = struct.unpack_from("<HHII", filesystem)
        if magic != 0x1985 or not 12 <= length <= len(filesystem) or crc != raw_crc(filesystem[:8]):
            raise ValueError(f"invalid JFFS2 header in {name.decode()}")


def raw_crc(data):
    return zlib.crc32(data, 0xffffffff) ^ 0xffffffff


def cal_record(name, data, user=False):
    header = struct.pack("<4sBBH16sII", b"ConF", 2, 0, int(user),
                         name, len(data), raw_crc(data))
    record = header + struct.pack("<I", raw_crc(header)) + data
    return record.ljust((len(record) + 3) & ~3, b"\xff")
