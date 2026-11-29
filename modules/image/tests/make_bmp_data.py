#!/usr/bin/env python3
"""Makes tests/bmp_data.h: small BMPs of every depth, header and RLE form bmp_decode reads,
each written here byte by byte from known pixels, with those pixels as the reference. Each file
is also decoded by Pillow, and the script stops if Pillow's pixels differ from the reference,
so the reference is two decoders' answer, not only this script's. Two places Pillow is not
taken as the reference: an RLE delta, after which Pillow (12.1) loses the rest of the image;
an RLE image that ends early, which it refuses; and RLE4, where it drops the last pixel of an
odd absolute run and misreads short encoded runs. Those files are checked against their
written grid alone, and an RLE8 file with none of them is checked by Pillow. A 16-bit channel is scaled to
eight bits as Pillow does, rounded down: v * 255 / 31.

    python3 modules/image/tests/make_bmp_data.py   (Pillow 9.1 or later, for RLE4)
"""
import io
import os
import struct
import sys

W, H = 7, 5  # odd, so every depth's rows are padded


def le16(v): return struct.pack('<H', v)
def le32(v): return struct.pack('<I', v & 0xffffffff)
def lei32(v): return struct.pack('<i', v)


def palette(n):
    return [((i * 37) & 255, (i * 91 + 17) & 255, (255 - i * 53) & 255) for i in range(n)]


def idx(x, y, n): return (x * 3 + y * 5) % n


def file_of(dib, pal_bytes, pixels):
    off = 14 + len(dib) + len(pal_bytes)
    head = b'BM' + le32(off + len(pixels)) + le16(0) + le16(0) + le32(off)
    return head + dib + pal_bytes + pixels


def info(w, h, bits, comp=0, colors=0, size=40, masks=None):
    d = le32(size) + lei32(w) + lei32(h) + le16(1) + le16(bits) + le32(comp) + le32(0) + le32(2835) + le32(2835) + le32(colors) + le32(0)
    if size > 40:
        m = list(masks or (0, 0, 0, 0)) + [0] * 4
        d += le32(m[0]) + le32(m[1]) + le32(m[2])
        if size >= 56: d += le32(m[3])
        d += b'\0' * (size - len(d))
    return d


def pal4(colors): return b''.join(bytes((b, g, r, 0)) for r, g, b in colors)


def rows(bits, w, h, value_of, top_down=False):
    out = b''
    order = range(h) if top_down else range(h - 1, -1, -1)
    for y in order:
        bitbuf, nbits, row = 0, 0, bytearray()
        for x in range(w):
            v = value_of(x, y)
            if bits <= 8:
                bitbuf = (bitbuf << bits) | v; nbits += bits
                if nbits == 8: row.append(bitbuf); bitbuf, nbits = 0, 0
            elif bits == 16: row += le16(v)
            elif bits == 24: row += bytes(v)
            else: row += le32(v)
        if nbits: row.append(bitbuf << (8 - nbits))
        while len(row) % 4: row.append(0)
        out += row
    return out


def rgb(x, y): return (x * 36) & 255, (y * 50) & 255, ((x + y) * 20) & 255


def scale(v, bits): return (v * 255) // ((1 << bits) - 1)


cases = []  # (name, bytes, reference RGBA, reference indexes or None, how Pillow is checked)


def add(name, data, ref, index=None, pillow='exact'):
    cases.append((name, data, bytes(ref), bytes(index) if index is not None else None, pillow))


def palette_case(name, bits, n=None, top_down=False, core=False, colors=0):
    n = n or (1 << bits)
    pal = palette(n)
    ref, ix = [], []
    for y in range(H):
        for x in range(W):
            i = idx(x, y, n); ix.append(i); ref += list(pal[i]) + [255]
    if core:
        dib = le32(12) + le16(W) + le16(H) + le16(1) + le16(bits)
        pb = b''.join(bytes((b, g, r)) for r, g, b in pal)
    else:
        dib = info(W, -H if top_down else H, bits, colors=colors)
        pb = pal4(pal)
    add(name, file_of(dib, pb, rows(bits, W, H, lambda x, y: idx(x, y, n), top_down)), ref, ix)


palette_case('p1', 1)
palette_case('p4', 4)
palette_case('p8', 8)
palette_case('p8_top', 8, top_down=True)
palette_case('p8_ten', 8, n=10, colors=10)
palette_case('core8', 8, core=True)


def true_case(name, bits, top_down=False, comp=0, size=40, masks=None, after=b'', alpha=None):
    ref = []
    def val(x, y):
        r, g, b = rgb(x, y)
        a = alpha(x, y) if alpha else 255
        if bits == 24: return (b, g, r)
        if bits == 16:
            if masks and masks[1] == 0x07e0: return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
            return ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3)
        if alpha: return (a << 24) | (r << 16) | (g << 8) | b
        return (0x5a << 24) | (r << 16) | (g << 8) | b  # a fourth byte that must be ignored
    for y in range(H):
        for x in range(W):
            r, g, b = rgb(x, y)
            if bits == 16 and masks and masks[1] == 0x07e0: ref += [scale(r >> 3, 5), scale(g >> 2, 6), scale(b >> 3, 5), 255]
            elif bits == 16: ref += [scale(r >> 3, 5), scale(g >> 3, 5), scale(b >> 3, 5), 255]
            else: ref += [r, g, b, alpha(x, y) if alpha else 255]
    dib = info(W, -H if top_down else H, bits, comp=comp, size=size, masks=masks)
    add(name, file_of(dib, after, rows(bits, W, H, val, top_down)), ref)


true_case('rgb16', 16)
true_case('bf565', 16, comp=3, masks=(0xf800, 0x07e0, 0x001f), after=le32(0xf800) + le32(0x07e0) + le32(0x001f))
true_case('rgb24', 24)
true_case('rgb24_top', 24, top_down=True)
true_case('rgb32', 32)
argb = (0x00ff0000, 0x0000ff00, 0x000000ff, 0xff000000)
true_case('v4_argb', 32, comp=3, size=108, masks=argb, alpha=lambda x, y: (x * 40 + y) & 255)
true_case('v5_argb', 32, comp=3, size=124, masks=argb, alpha=lambda x, y: (255 - x * 30) & 255)


def rle_case(name, bits, delta=True):
    """Bottom-up. Row 0 (the bottom): an encoded run of 4 and an absolute run of 3. Row 1: a delta
    of (2, 1), skipping the rest of row 1 and two pixels of row 2, then a run to its end. Row 3:
    an absolute run of the whole row. Row 4 (the top): left as index 0 by an end of image."""
    n = 1 << bits
    pal = palette(n)
    grid = [[0] * W for _ in range(H)]  # by row from the bottom
    s = bytearray()
    def enc(count, a, b=None):
        if bits == 8: s.extend((count, a))
        else: s.extend((count, (a << 4) | (b if b is not None else a)))
    def absolute(vals):
        s.extend((0, len(vals)))
        if bits == 8: body = bytes(vals)
        else: body = bytes(((vals[i] << 4) | (vals[i + 1] if i + 1 < len(vals) else 0)) for i in range(0, len(vals), 2))
        s.extend(body)
        if len(body) % 2: s.append(0)
    # row 0
    if bits == 8: enc(4, 5); grid[0][0:4] = [5] * 4
    else: enc(4, 5, 9); grid[0][0:4] = [5, 9, 5, 9]
    absolute([1, 2, 3]); grid[0][4:7] = [1, 2, 3]
    s.extend((0, 0))
    if delta:  # row 1: x 0; delta (2, 1) to row 2, x 2
        s.extend((0, 2, 2, 1))
        if bits == 8: enc(5, 7); grid[2][2:7] = [7] * 5
        else: enc(5, 7, 3); grid[2][2:7] = [7, 3, 7, 3, 7]
        s.extend((0, 0))
    else:  # rows 1 and 2 runs of the whole row
        for r in (1, 2):
            if bits == 8: enc(7, 7 + r); grid[r] = [7 + r] * 7
            else: enc(7, 7, r); grid[r] = [7, r, 7, r, 7, r, 7]
            s.extend((0, 0))
    # row 3
    vals = [(i * 2 + 1) % n for i in range(W)]
    def whole_row(v): absolute(v)
    whole_row(vals); grid[3] = vals
    s.extend((0, 0))
    if not delta:  # row 4 too: Pillow refuses an image that ends early
        whole_row(list(reversed(vals))); grid[4] = list(reversed(vals))
        s.extend((0, 0))
    s.extend((0, 1))  # end of image: with a delta, row 4 stays 0
    ref, ix = [], []
    for y in range(H):  # top first
        for x in range(W):
            i = grid[H - 1 - y][x]; ix.append(i); ref += list(pal[i]) + [255]
    dib = info(W, H, bits, comp=1 if bits == 8 else 2)
    add(name, file_of(dib, pal4(pal), bytes(s)), ref, ix, pillow='exact' if not delta and bits == 8 else None)


rle_case('rle8', 8)
rle_case('rle4', 4)
rle_case('rle8_plain', 8, delta=False)
rle_case('rle4_plain', 4, delta=False)


def check_with_pillow():
    from PIL import Image
    bad = 0
    for name, data, ref, _, how in cases:
        if how is None: continue
        im = Image.open(io.BytesIO(data))
        im.load()
        got = im.convert('RGBA').tobytes()
        if got != ref:
            bad += 1
            diffs = [i for i in range(len(ref)) if got[i] != ref[i]]
            print(f'{name}: Pillow differs at {len(diffs)} bytes, first {diffs[0]}: '
                  f'{list(got[diffs[0] & ~3:(diffs[0] & ~3) + 4])} for {list(ref[diffs[0] & ~3:(diffs[0] & ~3) + 4])}', file=sys.stderr)
    if bad: sys.exit(f'{bad} of {len(cases)} files differ from Pillow')


def emit(path):
    out = ['// Made by make_bmp_data.py: BMP files, each with its pixels (RGBA, top row first) and,',
           '// for a palette image, its indexes. Pillow decodes each to the same pixels.',
           '#pragma once', f'// {W} x {H} each.']
    def arr(n, b):
        lines = [f'static const unsigned char {n}[] = {{']
        for i in range(0, len(b), 24):
            lines.append('    ' + ', '.join(f'0x{v:02x}' for v in b[i:i + 24]) + ',')
        lines.append('};')
        return lines
    for name, data, ref, ix, _ in cases:
        out += arr(f'k_bmp_{name}', data) + arr(f'k_bmp_{name}_rgba', ref)
        if ix is not None: out += arr(f'k_bmp_{name}_index', ix)
    open(path, 'w').write('\n'.join(out) + '\n')


check_with_pillow()
emit(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'bmp_data.h'))
print(f'{len(cases)} files; {sum(1 for c in cases if c[4])} checked by Pillow')
