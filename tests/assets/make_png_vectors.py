#!/usr/bin/env python3
"""Writes png_vectors.inc: small PNG files made with Python's zlib (as image editors make them: dynamic
Huffman codes, every filter, palettes, transparency, 1-16 bit samples, Adam7) with the pixels a decoder
must give for them, as 0xAARRGGBB. Run it again after changing the cases."""
import struct, zlib, random, pathlib

def chunk(t, body):
    return struct.pack(">I", len(body)) + t + body + struct.pack(">I", zlib.crc32(t + body) & 0xFFFFFFFF)

def png(w, h, depth, color, rows_raw, extra=b"", interlace=0, level=9):
    ihdr = struct.pack(">IIBBBBB", w, h, depth, color, 0, 0, interlace)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + extra + chunk(b"IDAT", zlib.compress(rows_raw, level)) + chunk(b"IEND", b"")

def filt(rows, bpp, kinds):
    """Applies PNG filters (kinds per row) to raw scanlines."""
    out, prev = b"", bytes(len(rows[0]))
    for r, k in zip(rows, kinds):
        f = bytearray()
        for i, x in enumerate(r):
            a = r[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if k == 0: p = 0
            elif k == 1: p = a
            elif k == 2: p = b
            elif k == 3: p = (a + b) // 2
            else:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                p = a if pa <= pb and pa <= pc else b if pb <= pc else c
            f.append((x - p) & 255)
        out += bytes([k]) + bytes(f)
        prev = r
    return out

def pack_bits(values, depth):
    out, acc, n = bytearray(), 0, 0
    for v in values:
        acc = (acc << depth) | v
        n += depth
        if n == 8:
            out.append(acc); acc = n = 0
    if n: out.append(acc << (8 - n))
    return bytes(out)

rnd = random.Random(64)
cases = []

# RGB, 8 bits, every filter.
w, h = 13, 7
px = [[(rnd.randrange(256), rnd.randrange(256), (x * 19 + y * 7) & 255) for x in range(w)] for y in range(h)]
rows = [bytes(c for p in r for c in p) for r in px]
cases.append(("rgb8_filters", png(w, h, 8, 2, filt(rows, 3, [0, 1, 2, 3, 4, 4, 3])),
              w, h, [0xFF000000 | p[0] << 16 | p[1] << 8 | p[2] for r in px for p in r]))

# Palette, 4 bits, with tRNS.
w, h = 10, 5
pal = [(i * 16, 255 - i * 16, (i * 37) & 255) for i in range(16)]
trns = bytes([0, 128] + [255] * 3)
idx = [[(x + y * 3) % 16 for x in range(w)] for y in range(h)]
rows = [pack_bits(r, 4) for r in idx]
extra = chunk(b"PLTE", bytes(c for p in pal for c in p)) + chunk(b"tRNS", trns)
alpha = lambda i: trns[i] if i < len(trns) else 255
cases.append(("pal4_trns", png(w, h, 4, 3, filt(rows, 1, [0, 1, 2, 3, 4]), extra), w, h,
              [alpha(i) << 24 | pal[i][0] << 16 | pal[i][1] << 8 | pal[i][2] for r in idx for i in r]))

# Gray, 16 bits, Adam7.
w, h = 9, 9
g = [[(x * 7000 + y * 1234) & 0xFFFF for x in range(w)] for y in range(h)]
passes = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]
raw = b""
for (x0, y0, dx, dy) in passes:
    sub = [[g[y][x] for x in range(x0, w, dx)] for y in range(y0, h, dy)]
    if not sub or not sub[0]: continue
    rows = [b"".join(struct.pack(">H", v) for v in r) for r in sub]
    raw += filt(rows, 2, [4] * len(rows))
cases.append(("gray16_adam7", png(w, h, 16, 0, raw, interlace=1), w, h,
              [0xFF000000 | (v >> 8) * 0x010101 for r in g for v in r]))

# Gray and alpha, 8 bits.
w, h = 5, 3
ga = [[(x * 50, 255 - y * 100) for x in range(w)] for y in range(h)]
rows = [bytes(c for p in r for c in p) for r in ga]
cases.append(("graya8", png(w, h, 8, 4, filt(rows, 2, [1, 4, 2]), level=1), w, h,
              [p[1] << 24 | p[0] * 0x010101 for r in ga for p in r]))

# RGBA, 16 bits.
w, h = 4, 4
q = [[(rnd.randrange(65536), rnd.randrange(65536), rnd.randrange(65536), rnd.randrange(65536)) for x in range(w)] for y in range(h)]
rows = [b"".join(struct.pack(">HHHH", *p) for p in r) for r in q]
cases.append(("rgba16", png(w, h, 16, 6, filt(rows, 8, [3, 4, 0, 1])), w, h,
              [(p[3] >> 8) << 24 | (p[0] >> 8) << 16 | (p[1] >> 8) << 8 | (p[2] >> 8) for r in q for p in r]))

# Gray, 1 bit.
w, h = 11, 3
b1 = [[(x ^ y) & 1 for x in range(w)] for y in range(h)]
rows = [pack_bits(r, 1) for r in b1]
cases.append(("gray1", png(w, h, 1, 0, filt(rows, 1, [0, 2, 0])), w, h,
              [0xFF000000 | (0xFFFFFF if v else 0) for r in b1 for v in r]))

out = ["// Made by make_png_vectors.py; do not edit.", "struct PngVector { const char* name; std::vector<uint8_t> file; int w, h; std::vector<uint32_t> pixels; };",
       "static const std::vector<PngVector>& png_vectors() {", "    static const std::vector<PngVector> v = {"]
for name, data, w, h, pixels in cases:
    out.append(f'        {{"{name}", {{' + ",".join(str(b) for b in data) + f"}}, {w}, {h}, {{" + ",".join(f"0x{p:08X}u" for p in pixels) + "}},")
out += ["    };", "    return v;", "}", ""]
pathlib.Path(__file__).with_name("png_vectors.inc").write_text("\n".join(out))
