#!/usr/bin/env python3
"""Writes the look-alike Zaurus LC Fonts Frond supplies when there is no CS0 dump.

Seven Qt/Embedded 2.x QPF files, lcfont_{100,120,160,180,200,240,360}_50_t10.qpf, 1-bit, with the
JIS X 0208 character set plus ASCII and half-width katakana, laid out like Sharp's: ascent = size,
descent 0, full-width glyphs one size wide and half-width ones half, each glyph cropped to its rows
of ink and stored rotated for the sideways panel.

Sources (all free to bundle, see licences/):
  10 px  M+ BITMAP FONTS (xfonts-mplus): mplus_j10r, mplus_j10r-iso, mplus_j10r-jisx0201
  12 px  Shinonome (xfonts-shinonome): shnmk12, shnm6x12a, shnm6x12r
  16-36  Noto Sans CJK JP (Light to 20 px, Regular at 24, Medium at 36), ASCII from Noto Sans
         Mono CJK JP Regular, drawn 1-bit
Needs Pillow with FreeType.

    tools/make-zaurus-lcfonts.py [--qpf-dir DIR] [--output core/src/common/storage/ZaurusLcFontsData.inc]

The output is the seven files back to back, zlib-compressed and base64-encoded, for
storage/ZaurusLcFonts.cpp. Every file is parsed back and checked against the drawn glyphs.
"""
import argparse
import base64
import gzip
import pathlib
import struct
import zlib

from PIL import Image, ImageDraw, ImageFont

HEIGHTS = (10, 12, 16, 18, 20, 24, 36)
X11 = pathlib.Path('/usr/share/fonts/X11/misc')
NOTO = pathlib.Path('/usr/share/fonts/opentype/noto')
NOTO_LIGHT = NOTO / 'NotoSansCJK-Light.ttc'
NOTO_REGULAR = NOTO / 'NotoSansCJK-Regular.ttc'
NOTO_MEDIUM = NOTO / 'NotoSansCJK-Medium.ttc'
NOTO_JP, NOTO_MONO_JP = 0, 5  # faces in the .ttc files
# Noto Sans CJK's ideographic em box runs from 0.88 em above the baseline to 0.12 below; the
# cell is the em box.
NOTO_ASCENT = 0.88
YEN = '\u00a5'  # drawn for U+005C
# Box drawing lines run to the cell edges to join up with the next cell, so their overflow is cut off.
BOX_DRAWING_FIRST, BOX_DRAWING_LAST = 0x2500, 0x257f
ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_OUTPUT = ROOT / 'core/src/common/storage/ZaurusLcFontsData.inc'


# Character set

def jis_to_unicode():
    """JIS X 0208 row/cell code -> the Unicode points it maps to (EUC-JP and CP932 tables)."""
    out = {}
    for row in range(0x21, 0x75):
        for cell in range(0x21, 0x7f):
            code = row << 8 | cell
            points = []
            try:
                points.append(ord(bytes([row | 0x80, cell | 0x80]).decode('euc_jp')))
            except UnicodeDecodeError:
                continue
            # CP932 maps a few symbols to other points (～ for 〜, ∥ for ‖, － for −, ...); both get the glyph.
            s1 = (row + 1) // 2 + (0x70 if row <= 0x5e else 0xb0)
            s2 = cell + (0x1f if row & 1 else 0x7e)
            if s2 >= 0x7f and row & 1:
                s2 += 1
            try:
                alt = ord(bytes([s1, s2]).decode('cp932'))
                if alt not in points:
                    points.append(alt)
            except UnicodeDecodeError:
                pass
            out[code] = points
    return out


def charset():
    """Unicode point -> ('full', JIS code or None) or ('half', JIS X 0201 code)."""
    chars = {}
    for code, points in jis_to_unicode().items():
        for point in points:
            chars.setdefault(point, ('full', code))
    for c in range(0x20, 0x7f):
        chars[c] = ('half', c)
    for c in range(0xff61, 0xffa0):
        chars[c] = ('half', c - 0xff61 + 0xa1)
    return chars


# PCF bitmap fonts

def load_pcf(path):
    """Glyphs of a PCF font: encoding -> rows of 0/1 over the glyph's bounding box, plus metrics."""
    d = gzip.open(path).read() if path.suffix == '.gz' else path.read_bytes()
    if d[:4] != b'\x01fcp':
        raise ValueError(f'{path} is not a PCF font')
    count, = struct.unpack_from('<I', d, 4)
    toc = {}
    for i in range(count):
        kind, _, _, offset = struct.unpack_from('<IIII', d, 8 + 16 * i)
        toc[kind] = offset

    def table(kind):
        fmt, = struct.unpack_from('<I', d, toc[kind])
        return fmt, '>' if fmt & 4 else '<', toc[kind] + 4

    fmt, e, o = table(1 << 2)  # metrics
    if fmt & 0x100:
        n, = struct.unpack_from(e + 'H', d, o)
        metrics = [tuple(b - 0x80 for b in d[o + 2 + 5 * i:o + 7 + 5 * i]) for i in range(n)]
    else:
        n, = struct.unpack_from(e + 'I', d, o)
        metrics = [struct.unpack_from(e + '5h', d, o + 4 + 12 * i) for i in range(n)]
    fmt, e, o = table(1 << 3)  # bitmaps
    n, = struct.unpack_from(e + 'I', d, o)
    offsets = struct.unpack_from(e + f'{n}I', d, o + 4)
    bitmaps = o + 4 + 4 * n + 16
    pad, msb = 1 << (fmt & 3), bool(fmt & 8)
    if (fmt >> 4) & 3:
        raise ValueError(f'{path}: only byte-sized bitmap units are handled')
    fmt, e, o = table(1 << 5)  # encodings
    c1, c2, r1, r2, _ = struct.unpack_from(e + '5H', d, o)
    out = {}
    for r in range(r1, r2 + 1):
        for c in range(c1, c2 + 1):
            index, = struct.unpack_from(e + 'H', d, o + 10 + 2 * ((r - r1) * (c2 - c1 + 1) + c - c1))
            if index == 0xffff:
                continue
            left, right, width, ascent, descent = metrics[index]
            w, h = right - left, ascent + descent
            stride = ((w + 7) // 8 + pad - 1) // pad * pad
            rows = []
            for y in range(h):
                row = []
                for x in range(w):
                    byte = d[bitmaps + offsets[index] + y * stride + x // 8]
                    row.append((byte >> (7 - x % 8)) & 1 if msb else (byte >> (x % 8)) & 1)
                rows.append(row)
            out[r << 8 | c] = {'left': left, 'width': width, 'ascent': ascent, 'descent': descent, 'rows': rows}
    return out


def pcf_cell(glyph, height):
    """A PCF glyph in a width x height cell with the font's baseline kept, fitted to `height` rows
    by dropping the top row while it is blank, otherwise the bottom row."""
    width = glyph['width']
    ascent, descent = glyph['ascent'], glyph['descent']
    full = ascent + descent
    cell = [[0] * width for _ in range(full)]
    for y, row in enumerate(glyph['rows']):
        for x, bit in enumerate(row):
            if bit and 0 <= x + glyph['left'] < width:
                cell[y][x + glyph['left']] = 1
    while len(cell) > height:
        if not any(cell[0]):
            cell.pop(0)
        else:
            cell.pop()
    while len(cell) < height:
        cell.insert(0, [0] * width)
    return cell


class PcfSource:
    def __init__(self, height, full, ascii_font, kana_font):
        self.height = height
        self.full = load_pcf(X11 / f'{full}.pcf.gz')
        self.ascii = load_pcf(X11 / f'{ascii_font}.pcf.gz')
        self.kana = load_pcf(X11 / f'{kana_font}.pcf.gz')

    def cell(self, point, kind, code):
        if kind == 'full':
            glyph = self.full.get(code)
            if glyph is None:
                return None
            return pcf_cell(glyph, self.height)
        # Backslash shows as the yen sign, as in JIS X 0201 and Sharp's fonts.
        glyph = (self.ascii if code < 0x80 and code != 0x5c else self.kana).get(code)
        if glyph is None:
            return None
        return pcf_cell(glyph, self.height)


# Noto Sans CJK

def thin(cell):
    """Turns stems two pixels wide into one where that keeps every stroke connected: the right
    column of a vertical stem, then the lower row of a horizontal stroke. Dots stay whole."""
    h, w = len(cell), len(cell[0])
    g = [row[:] for row in cell]

    def at(x, y):
        return 1 if 0 <= x < w and 0 <= y < h and g[y][x] else 0

    def removable(x, y):
        # Not an end point, and the set neighbours form one group (the Zhang-Suen crossing test).
        p = [at(x, y - 1), at(x + 1, y - 1), at(x + 1, y), at(x + 1, y + 1),
             at(x, y + 1), at(x - 1, y + 1), at(x - 1, y), at(x - 1, y - 1)]
        return sum(p) >= 2 and sum(1 for i in range(8) if not p[i] and p[(i + 1) % 8]) == 1

    def run(x, y, dx, dy):
        n = 1
        for sign in (-1, 1):
            k = 1
            while at(x + sign * k * dx, y + sign * k * dy):
                n += 1
                k += 1
        return n

    for y in range(h):
        for x in range(1, w):
            if g[y][x] and g[y][x - 1] and not at(x + 1, y) and not at(x - 2, y) and \
                    run(x - 1, y, 0, 1) >= 3 and removable(x, y):
                g[y][x] = 0
    for x in range(w):
        for y in range(1, h):
            if g[y][x] and g[y - 1][x] and not at(x, y + 1) and not at(x, y - 2) and \
                    run(x, y - 1, 1, 0) >= 3 and removable(x, y):
                g[y][x] = 0
    return g


def fit(rows, top, bottom, baseline):
    """Fits ink that runs past rows top..bottom-1 into them, in place, keeping the baseline where it
    is, as Sharp's fonts do with their short descenders. A glyph wholly above or below the baseline
    (^, `, _) moves; otherwise rows past the baseline are merged in pairs, OR-ing them so strokes
    stay connected, picking the pairs that differ least (stems, gaps) until the ink fits."""
    def extent():
        inked = [y for y, row in enumerate(rows) if any(row)]
        return (inked[0], inked[-1]) if inked else (top, top)

    blank = [0] * len(rows[0])
    t, b = extent()
    if t < top and b < baseline:
        n = min(top - t, baseline - 1 - b)
        rows[:] = [blank[:] for _ in range(n)] + rows[:len(rows) - n]
    if b >= bottom and t >= baseline:
        n = min(b - bottom + 1, t - baseline)
        rows[:] = rows[n:] + [blank[:] for _ in range(n)]

    def cost(r):
        return sum(a != c for a, c in zip(rows[r], rows[r + 1]))

    t, b = extent()
    while b >= bottom:
        r = min(range(max(baseline, t), b), key=lambda r: (cost(r), -r))
        rows[r] = [a | c for a, c in zip(rows[r], rows[r + 1])]
        del rows[r + 1]
        rows.append(blank[:])
        b -= 1
    while t < top:
        r = min(range(t, min(baseline, b + 1) - 1), key=lambda r: (cost(r), r))
        rows[r + 1] = [a | c for a, c in zip(rows[r], rows[r + 1])]
        del rows[r]
        rows.insert(0, blank[:])
        t += 1


class NotoSource:
    # Sharp's strokes are one pixel up to 20 px and heavier above: Noto Sans CJK JP Light there,
    # Regular at 24 px and Medium at 36. The mono face only comes in Regular; it is thinned up to 20 px.
    def __init__(self, height):
        self.height = height
        weight = NOTO_LIGHT if height <= 20 else NOTO_REGULAR if height <= 24 else NOTO_MEDIUM
        self.full = ImageFont.truetype(str(weight), height, index=NOTO_JP)
        self.mono = ImageFont.truetype(str(NOTO_REGULAR), height, index=NOTO_MONO_JP)
        self.baseline = round(NOTO_ASCENT * height)

    def draw(self, font, char, width):
        """The glyph on its baseline in a cell `width` wide, fitted with fit(). Returns the cell and
        the number of ink pixels that still fell outside it."""
        pad = self.height // 2
        image = Image.new('L', (width, self.height + 2 * pad), 0)
        draw = ImageDraw.Draw(image)
        draw.fontmode = '1'  # FreeType's hinted monochrome rendering
        # Proportional glyphs (Greek, Cyrillic, quotes) are centred in the fixed cell.
        x = max(0, round((width - font.getlength(char)) / 2))
        draw.text((x, pad + self.baseline), char, font=font, fill=255, anchor='ls')
        pixels = image.load()
        rows = [[1 if pixels[x, y] else 0 for x in range(width)] for y in range(image.height)]
        if not BOX_DRAWING_FIRST <= ord(char) <= BOX_DRAWING_LAST:
            fit(rows, pad, pad + self.height, pad + self.baseline)
        cell = rows[pad:pad + self.height]
        return cell, sum(map(sum, rows)) - sum(map(sum, cell))

    def cell(self, point, kind, code):
        if kind == 'full':
            cell, lost = self.draw(self.full, chr(point), self.height)
        elif point < 0x80:
            cell, lost = self.draw(self.mono, YEN if point == 0x5c else chr(point), self.height // 2)
            cell = thin(cell) if self.height <= 20 else cell
        else:
            cell, lost = self.draw(self.full, chr(point), self.height // 2)
        if lost and not BOX_DRAWING_FIRST <= point <= BOX_DRAWING_LAST:
            raise ValueError(f'{self.height} px: U+{point:04X} lost {lost} pixels of ink at the cell edge')
        return cell


def source(height):
    if height == 10:
        return PcfSource(10, 'mplus_j10r', 'mplus_j10r-iso', 'mplus_j10r-jisx0201')
    if height == 12:
        return PcfSource(12, 'shnmk12', 'shnm6x12a', 'shnm6x12r')
    return NotoSource(height)


# QPF

def build_tree(codes):
    """Balanced tree of contiguous code ranges, in pre-order: (lo, hi, flags)."""
    ranges = []
    for c in sorted(codes):
        if ranges and ranges[-1][1] + 1 == c:
            ranges[-1][1] = c
        else:
            ranges.append([c, c])
    nodes = []

    def emit(lo, hi):
        mid = (lo + hi) // 2
        index = len(nodes)
        nodes.append(None)
        flags = 0
        if lo < mid:
            flags |= 1
        if mid < hi - 1:
            flags |= 2
        nodes[index] = (ranges[mid][0], ranges[mid][1], flags)
        if lo < mid:
            emit(lo, mid)
        if mid < hi - 1:
            emit(mid + 1, hi)

    emit(0, len(ranges))
    return nodes


def glyph_record(cell, advance):
    """Metrics and rotated bitmap for a cell (rows of 0/1, top row first, baseline at the bottom)."""
    height = len(cell)
    inked = [y for y, row in enumerate(cell) if any(row)]
    if not inked:
        metrics = struct.pack('BBBBbBbB', 1, advance, 0, 0, 0, advance, 0, 0)
        return metrics, bytes(advance)
    top, bottom = inked[0], inked[-1]
    h = bottom - top + 1
    linestep = (h + 7) // 8
    data = bytearray(linestep * advance)
    # Each column is a row of the stored bitmap, read from the glyph's bottom row up.
    for x in range(advance):
        for y in range(h):
            if cell[top + y][x]:
                bit = h - 1 - y
                data[x * linestep + bit // 8] |= 0x80 >> (bit % 8)
    metrics = struct.pack('BBBBbBbB', linestep, advance, h, 0, 0, advance, height - top, 0)
    return metrics, bytes(data)


def write_qpf(height, cells):
    header = bytes([height, 0, 0, 0, height, 1, 0, 1, 1, 0])
    nodes = build_tree(cells)
    out = bytearray(header)
    for lo, hi, flags in nodes:
        out += struct.pack('>HHB', lo, hi, flags)
    order = [c for lo, hi, _ in nodes for c in range(lo, hi + 1)]
    records = [glyph_record(cells[c], len(cells[c][0])) for c in order]
    for metrics, _ in records:
        out += metrics
    for _, data in records:
        out += data
    return bytes(out)


def parse_qpf(q):
    """Reads a QPF the way Sharp's Qt does: tree in pre-order, then metrics, then rotated data."""
    p = 10
    order = []

    def node():
        nonlocal p
        lo, hi, flags = struct.unpack_from('>HHB', q, p)
        p += 5
        me = [lo, hi, None, None]
        if flags & 1:
            me[2] = node()
        if flags & 2:
            me[3] = node()
        return me

    def walk(n):
        order.append(n)
        for child in n[2:]:
            if child:
                walk(child)

    root = node()
    walk(root)
    metrics = []
    for lo, hi, _, _ in order:
        for c in range(lo, hi + 1):
            metrics.append((c, struct.unpack_from('BBBBbBbB', q, p)))
            p += 8
    glyphs = {}
    for c, m in metrics:
        size = m[0] * m[1]
        glyphs[c] = (m, q[p:p + size])
        p += size
    if p != len(q):
        raise ValueError(f'parsed {p} of {len(q)} bytes')

    def lookup(n, c):
        while n:
            if c < n[0]:
                n = n[2]
            elif c > n[1]:
                n = n[3]
            else:
                return True
        return False

    return q[:10], glyphs, lambda c: lookup(root, c)


def unpack_glyph(height, m, data):
    linestep, w, h, _, bx, advance, by, _ = m
    cell = [[0] * advance for _ in range(height)]
    for y in range(h):
        for x in range(w):
            bit = h - 1 - y
            if data[x * linestep + bit // 8] & (0x80 >> (bit % 8)):
                cell[height - by + y][bx + x] = 1
    return cell


def check(height, qpf, cells):
    header, glyphs, lookup = parse_qpf(qpf)
    if header[0] != height or header[1] != 0 or set(glyphs) != set(cells):
        raise ValueError(f'{height} px: header or character set differs')
    for c, cell in cells.items():
        if not lookup(c):
            raise ValueError(f'{height} px: U+{c:04X} is not reachable in the tree')
        m, data = glyphs[c]
        if unpack_glyph(height, m, data) != cell:
            raise ValueError(f'{height} px: U+{c:04X} reads back differently')


def make(height, chars):
    src = source(height)
    cells = {}
    missing = []
    for point, (kind, code) in sorted(chars.items()):
        cell = src.cell(point, kind, code)
        if cell is None:
            missing.append(point)
            continue
        want = height if kind == 'full' else height // 2
        if len(cell) != height or any(len(row) != want for row in cell):
            raise ValueError(f'{height} px: U+{point:04X} drew {len(cell[0])}x{len(cell)}')
        cells[point] = cell
    qpf = write_qpf(height, cells)
    check(height, qpf, cells)
    return qpf, missing


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--qpf-dir', type=pathlib.Path, help='also write the seven .qpf files here')
    parser.add_argument('--output', type=pathlib.Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args()
    chars = charset()
    fonts = []
    for height in HEIGHTS:
        qpf, missing = make(height, chars)
        fonts.append(qpf)
        print(f'lcfont_{height * 10}_50_t10.qpf: {len(qpf)} bytes, {len(chars) - len(missing)} glyphs'
              + (f', missing {" ".join(f"U+{c:04X}" for c in missing)}' if missing else ''))
        if args.qpf_dir:
            args.qpf_dir.mkdir(parents=True, exist_ok=True)
            (args.qpf_dir / f'lcfont_{height * 10}_50_t10.qpf').write_bytes(qpf)
    blob = b''.join(fonts)
    packed = zlib.compress(blob, 9)
    text = base64.b64encode(packed).decode()
    lines = [
        '// Generated by tools/make-zaurus-lcfonts.py. Do not edit.',
        '// Look-alike Zaurus LC Fonts: M+ BITMAP FONTS (10 px, licences/mplus-bitmap-fonts-LICENSE),',
        '// Shinonome (12 px, licences/shinonome-PUBLIC-DOMAIN) and Noto Sans CJK JP (16 to 36 px,',
        '// Copyright 2014-2021 Adobe, SIL Open Font License 1.1, licences/noto-sans-cjk-OFL).',
        '// The seven QPF files back to back, zlib-compressed, base64.',
        f'constexpr uint32_t lcFontSizes[] = {{{", ".join(str(len(f)) for f in fonts)}}};',
        f'constexpr size_t lcFontPackedBytes = {len(packed)};',
        'constexpr const char lcFontPacked[] =',
    ]
    for i in range(0, len(text), 120):
        lines.append(f'    "{text[i:i + 120]}"')
    lines[-1] += ';'
    args.output.write_text('\n'.join(lines) + '\n')
    print(f'{len(blob)} bytes, {len(packed)} compressed, {args.output.stat().st_size} in {args.output}')


if __name__ == '__main__':
    main()
