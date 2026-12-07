"""Decode the block table and LDI/LZX frames used by Windows CE 4.2 XIP files."""

import struct


class BitStream:
    def __init__(self, data):
        self.data = data
        self.position = 0
        self.word = 0
        self.remaining = 0

    def take(self, count):
        value = 0
        while count:
            if not self.remaining:
                self.word, = struct.unpack('<H', self.raw(2))
                self.remaining = 16
            width = min(count, self.remaining)
            self.remaining -= width
            value = (value << width) | ((self.word >> self.remaining) & ((1 << width) - 1))
            count -= width
        return value

    def raw(self, size):
        end = self.position + size
        if end > len(self.data):
            raise ValueError('Truncated LZX frame.')
        data = self.data[self.position:end]
        self.position = end
        return data


def huffman(lengths):
    table = {}
    code = 0
    for width in range(1, 17):
        code <<= 1
        for symbol, length in enumerate(lengths):
            if length == width:
                if code >= 1 << width:
                    raise ValueError('Invalid LZX Huffman tree.')
                table[width, code] = symbol
                code += 1
    return table


def symbol(bits, table):
    code = 0
    for width in range(1, 17):
        code = (code << 1) | bits.take(1)
        if (width, code) in table:
            return table[width, code]
    raise ValueError('Invalid LZX Huffman code.')


def read_lengths(bits, lengths, start, end):
    pretree = huffman([bits.take(4) for _ in range(20)])
    while start < end:
        delta = symbol(bits, pretree)
        count = 1
        if delta == 17:
            count, length = bits.take(4) + 4, 0
        elif delta == 18:
            count, length = bits.take(5) + 20, 0
        else:
            if delta == 19:
                count = bits.take(1) + 4
                delta = symbol(bits, pretree)
                if delta > 16:
                    raise ValueError('Invalid LZX length delta.')
            length = (lengths[start] - delta) % 17
        if count > end - start:
            raise ValueError('LZX tree exceeds its symbol count.')
        lengths[start:start + count] = [length] * count
        start += count


EXTRA_BITS = [max(0, min(17, slot // 2 - 1)) for slot in range(50)]
POSITION_BASE = [sum(1 << width for width in EXTRA_BITS[:slot]) for slot in range(50)]


def lzx_frame(data, window_bits, size):
    slots = (30, 32, 34, 36, 38, 42, 50)[window_bits - 15]
    main_lengths = [0] * (256 + slots * 8)
    length_lengths = [0] * 249
    bits = BitStream(data)
    intel_size = bits.take(32) if bits.take(1) else 0
    offsets = [1, 1, 1]
    output = bytearray()
    while len(output) < size:
        kind = bits.take(3)
        length = bits.take(24)
        if not 0 < length <= size - len(output):
            raise ValueError('Invalid LZX block size.')
        if kind == 3:
            # Raw blocks start at the next word, even when the header ends on a word boundary.
            if not bits.remaining:
                bits.take(16)
            bits.remaining = 0
            offsets = list(struct.unpack('<3I', bits.raw(12)))
            output.extend(bits.raw(length + (length & 1))[:length])
            continue
        if kind not in (1, 2):
            raise ValueError('Invalid LZX block type.')
        aligned = huffman([bits.take(3) for _ in range(8)]) if kind == 2 else None
        read_lengths(bits, main_lengths, 0, 256)
        read_lengths(bits, main_lengths, 256, len(main_lengths))
        read_lengths(bits, length_lengths, 0, len(length_lengths))
        main_tree, length_tree = huffman(main_lengths), huffman(length_lengths)
        end = len(output) + length
        while len(output) < end:
            code = symbol(bits, main_tree)
            if code < 256:
                output.append(code)
                continue
            slot, count = divmod(code - 256, 8)
            if count == 7:
                count += symbol(bits, length_tree)
            count += 2
            if slot < 3:
                distance = offsets[slot]
                offsets[slot], offsets[0] = offsets[0], distance
            else:
                width = EXTRA_BITS[slot]
                distance = POSITION_BASE[slot] - 2
                if aligned is not None and width >= 3:
                    distance += (bits.take(width - 3) << 3) | symbol(bits, aligned)
                else:
                    distance += bits.take(width)
                offsets = [distance, offsets[0], offsets[1]]
            if not 0 < distance <= min(1 << window_bits, len(output)) or count > end - len(output):
                raise ValueError('Invalid LZX match.')
            for _ in range(count):
                output.append(output[-distance])

    if intel_size:
        position = 0
        while position < len(output) - 10:
            if output[position] != 0xe8:
                position += 1
                continue
            address, = struct.unpack_from('<i', output, position + 1)
            if -position <= address < intel_size:
                relative = address - position if address >= 0 else address + intel_size
                struct.pack_into('<i', output, position + 1, relative)
            position += 5
    return output


def decompress(data, size):
    if len(data) < 3 or int.from_bytes(data[:3], 'little') != size or size <= 0:
        raise ValueError('Invalid CE compressed file size.')
    blocks = (size + 4095) // 4096
    start = 3 * (blocks + 1)
    output = bytearray()
    for block in range(blocks):
        table_entry = 3 * (block + 1)
        end = int.from_bytes(data[table_entry:table_entry + 3], 'little')
        expected = min(4096, size - len(output))
        if not start + 8 <= end <= len(data):
            raise ValueError('Invalid CE compressed block table.')
        window_bits, expanded = struct.unpack_from('<II', data, start)
        if window_bits not in range(15, 22) or expanded != expected:
            raise ValueError('Invalid LDI block header.')
        start += 8
        pending = expanded
        while pending:
            if start + 8 > end:
                raise ValueError('Truncated LDI frame header.')
            packed, expanded = struct.unpack_from('<II', data, start)
            start += 8
            if not 0 < packed <= end - start or not 0 < expanded <= pending:
                raise ValueError('Invalid LDI frame size.')
            output.extend(lzx_frame(data[start:start + packed], window_bits, expanded))
            start += packed
            pending -= expanded
        if start != end:
            raise ValueError('Extra data in LDI block.')
    if start != len(data):
        raise ValueError('Extra data in CE compressed file.')
    return bytes(output)
