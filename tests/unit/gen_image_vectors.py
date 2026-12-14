#!/usr/bin/env python3
"""Writes the test pictures for test_image.c as a C header: BMP, PNG and PPM
files built byte by byte here (PNG pixels compressed by the host's zlib), each
with the pixels it shows as 0xAARRGGBB. Usage: gen_image_vectors.py out.h"""
import struct
import sys
import zlib


def argb(r, g, b, a=255):
    return a << 24 | r << 16 | g << 8 | b


# --- PNG -------------------------------------------------------------------------------------------

def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    return a if pa <= pb and pa <= pc else b if pb <= pc else c


def filt(kind, row, prev, bpp):
    """Filters one row of bytes with filter type kind."""
    out = bytearray()
    for i, x in enumerate(row):
        a = row[i - bpp] if i >= bpp else 0
        b = prev[i] if prev else 0
        c = prev[i - bpp] if prev and i >= bpp else 0
        pred = [0, a, b, (a + b) // 2, paeth(a, b, c)][kind]
        out.append((x - pred) & 255)
    return bytes([kind]) + bytes(out)


def pack_row(samples, depth):
    """Samples of depth bits into bytes, most significant first."""
    if depth == 16:
        return b"".join(struct.pack(">H", s) for s in samples)
    if depth == 8:
        return bytes(samples)
    out, acc, n = bytearray(), 0, 0
    for s in samples:
        acc = acc << depth | s
        n += depth
        if n == 8:
            out.append(acc)
            acc, n = 0, 0
    if n:
        out.append(acc << (8 - n))
    return bytes(out)


CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}


def png(w, h, depth, ctype, samples, interlace=False, extra=b"", level=9):
    """samples[y][x] is a tuple of the pixel's samples."""
    ch = CHANNELS[ctype]
    bpp = max(1, depth * ch // 8)
    raw = bytearray()
    passes = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]
    if not interlace:
        passes = [(0, 0, 1, 1)]
    k = 0
    for x0, y0, dx, dy in passes:
        xs = list(range(x0, w, dx))
        prev = None
        for y in range(y0, h, dy):
            if not xs:
                break
            row = pack_row([s for x in xs for s in samples[y][x]], depth)
            raw += filt(k % 5, row, prev, bpp)  # every filter type in turn
            k += 1
            prev = row
    ihdr = struct.pack(">IIBBBBB", w, h, depth, ctype, 0, 0, 1 if interlace else 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + extra + chunk(b"tEXt", b"Comment\0test") +
            chunk(b"IDAT", zlib.compress(bytes(raw), level)) + chunk(b"IEND", b""))


def png_vectors():
    v = []
    # 8-bit colour, 5 x 4: every filter
    px = [[((x * 50) & 255, (y * 70) & 255, (x * y * 13) & 255) for x in range(5)] for y in range(4)]
    v.append(("PNG_RGB8", png(5, 4, 8, 2, px), [argb(*p) for r in px for p in r]))
    # 8-bit colour with alpha, interlaced, 9 x 7 (every Adam7 pass)
    px = [[(x * 28, y * 36, 200 - x * 10, (x * 31 + y * 17) & 255) for x in range(9)] for y in range(7)]
    v.append(("PNG_RGBA8_ADAM7", png(9, 7, 8, 6, px, interlace=True), [argb(r, g, b, a) for row in px for r, g, b, a in row]))
    # 16-bit colour with alpha: the high byte counts
    px = [[(x * 4000, y * 9000, 0xFFFF - x * 3000, 0x8000 + y * 100) for x in range(3)] for y in range(2)]
    v.append(("PNG_RGBA16", png(3, 2, 16, 6, px), [argb(r >> 8, g >> 8, b >> 8, a >> 8) for row in px for r, g, b, a in row]))
    # 4-bit palette with tRNS for its first two colours, 7 x 3 (rows ending mid-byte)
    pal = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (10, 20, 30), (200, 100, 50)]
    trns = bytes([0, 128])
    extra = chunk(b"PLTE", bytes(c for p in pal for c in p)) + chunk(b"tRNS", trns)
    px = [[((x + y * 2) % 5,) for x in range(7)] for y in range(3)]
    alpha = list(trns) + [255] * 3
    v.append(("PNG_PAL4", png(7, 3, 4, 3, px, extra=extra), [argb(*pal[p[0]], alpha[p[0]]) for row in px for p in row]))
    # 1-bit grey, 10 x 2
    px = [[((x + y) % 2,) for x in range(10)] for y in range(2)]
    v.append(("PNG_GRAY1", png(10, 2, 1, 0, px), [argb(*(255 * p[0],) * 3) for row in px for p in row]))
    # 2-bit grey, interlaced
    px = [[((x * 3 + y) % 4,) for x in range(6)] for y in range(5)]
    v.append(("PNG_GRAY2_ADAM7", png(6, 5, 2, 0, px, interlace=True), [argb(*(85 * p[0],) * 3) for row in px for p in row]))
    # 16-bit grey with a transparent value
    px = [[(x * 0x1234,) for x in range(4)] for _ in range(2)]
    extra = chunk(b"tRNS", struct.pack(">H", 0x1234))
    v.append(("PNG_GRAY16_KEY", png(4, 2, 16, 0, px, extra=extra),
              [argb(*((p[0] >> 8),) * 3, 0 if p[0] == 0x1234 else 255) for row in px for p in row]))
    # 8-bit colour with a transparent colour
    px = [[(1, 2, 3) if x == 1 else (x, x, x) for x in range(3)]]
    extra = chunk(b"tRNS", struct.pack(">HHH", 1, 2, 3))
    v.append(("PNG_RGB8_KEY", png(3, 1, 8, 2, px, extra=extra), [argb(0, 0, 0), argb(1, 2, 3, 0), argb(2, 2, 2)]))
    # grey with alpha, stored (level 0) blocks
    px = [[(x * 60, 255 - x * 60) for x in range(4)]]
    v.append(("PNG_GA8", png(4, 1, 8, 4, px, level=0), [argb(g, g, g, a) for g, a in px[0]]))
    return v


# --- BMP -------------------------------------------------------------------------------------------

def bmp(w, h, bpp, rows, palette=None, comp=0, masks=None, top_down=False, header=40):
    """rows: bytes of each row from the top, unpadded."""
    stride = (w * bpp + 31) // 32 * 4
    data = b"".join(r + b"\0" * (stride - len(r)) for r in (rows if top_down else reversed(rows)))
    pal = b""
    if palette:
        pal = b"".join(bytes([b, g, r]) + (b"" if header == 12 else b"\0") for r, g, b in palette)
    if header == 12:
        dib = struct.pack("<IHHHH", 12, w, h, 1, bpp)
    else:
        dib = struct.pack("<IiiHHIIiiII", header, w, -h if top_down else h, 1, bpp, comp, len(data), 2835, 2835,
                          len(palette or []), 0)
        if header > 40:  # the masks inside the header, then zeros for the rest (colour space ...)
            dib += struct.pack("<IIII", *masks) + b"\0" * (header - 56)
        elif masks:
            dib += b"".join(struct.pack("<I", m) for m in masks)
    off = 14 + len(dib) + len(pal)
    return b"BM" + struct.pack("<IHHI", off + len(data), 0, 0, off) + dib + pal + data


def bmp_vectors():
    v = []
    px = [[(x * 40, y * 80, 255 - x * 40) for x in range(3)] for y in range(2)]
    rows = [b"".join(bytes([b, g, r]) for r, g, b in row) for row in px]
    v.append(("BMP_24", bmp(3, 2, 24, rows), [argb(*p) for row in px for p in row]))
    v.append(("BMP_24_CORE", bmp(3, 2, 24, rows, header=12), [argb(*p) for row in px for p in row]))
    # 32-bit, top-down, with an alpha mask (BITMAPV5HEADER)
    px = [[(x * 50, y * 50, 9, 100 + x) for x in range(4)] for y in range(2)]
    rows = [b"".join(struct.pack("<I", a << 24 | r << 16 | g << 8 | b) for r, g, b, a in row) for row in px]
    v.append(("BMP_32_V5", bmp(4, 2, 32, rows, comp=3, masks=(0xFF0000, 0xFF00, 0xFF, 0xFF000000), top_down=True,
                               header=124), [argb(r, g, b, a) for row in px for r, g, b, a in row]))
    # 32-bit BI_RGB: the fourth byte is not alpha
    rows = [b"".join(bytes([b, g, r, 0]) for r, g, b, _ in row) for row in px]
    v.append(("BMP_32", bmp(4, 2, 32, rows), [argb(r, g, b) for row in px for r, g, b, _ in row]))
    # 16-bit 5-6-5 with bit fields after a 40-byte header
    vals = [(31, 63, 0), (0, 0, 31), (16, 32, 8)]
    rows = [b"".join(struct.pack("<H", r << 11 | g << 5 | b) for r, g, b in vals)]
    v.append(("BMP_565", bmp(3, 1, 16, rows, comp=3, masks=(0xF800, 0x07E0, 0x001F)),
              [argb(r * 255 // 31, g * 255 // 63, b * 255 // 31) for r, g, b in vals]))
    # 16-bit 5-5-5 without bit fields
    vals = [(31, 0, 0), (0, 31, 31)]
    rows = [b"".join(struct.pack("<H", r << 10 | g << 5 | b) for r, g, b in vals)]
    v.append(("BMP_555", bmp(2, 1, 16, rows), [argb(r * 255 // 31, g * 255 // 31, b * 255 // 31) for r, g, b in vals]))
    # 8-bit palette, 1-bit palette (9 wide: a second byte)
    pal = [(i * 10, 255 - i * 10, 7) for i in range(20)]
    idx = [[(x + y * 5) % 20 for x in range(5)] for y in range(3)]
    v.append(("BMP_8", bmp(5, 3, 8, [bytes(r) for r in idx], palette=pal), [argb(*pal[i]) for r in idx for i in r]))
    pal = [(0, 0, 0), (255, 255, 255)]
    bits = [[(x * 3 + y) % 2 for x in range(9)] for y in range(2)]
    v.append(("BMP_1", bmp(9, 2, 1, [pack_row(r, 1) for r in bits], palette=pal), [argb(*pal[b]) for r in bits for b in r]))
    pal = [(i * 16, i * 16, 255 - i * 16) for i in range(16)]
    idx = [[(x * 7 + y) % 16 for x in range(3)] for y in range(2)]
    v.append(("BMP_4", bmp(3, 2, 4, [pack_row(r, 4) for r in idx], palette=pal), [argb(*pal[i]) for r in idx for i in r]))
    return v


# --- PPM -------------------------------------------------------------------------------------------

def ppm_vectors():
    px = [(255, 0, 0), (0, 128, 0), (1, 2, 3), (250, 250, 250)]
    return [
        ("PPM_P6", b"P6\n# made by a test\n2 2\n255\n" + bytes(c for p in px for c in p), [argb(*p) for p in px]),
        ("PPM_P3", b"P3 2 2 15 15 0 0  0 8 0\n# comment\n 1 2 3 15 15 15\n",
         [argb(255, 0, 0), argb(0, 136, 0), argb(17, 34, 51), argb(255, 255, 255)]),
        ("PPM_P5_16", b"P5 3 1 65535\n" + struct.pack(">HHH", 0, 0x8000, 0xFFFF), [argb(0, 0, 0), argb(127, 127, 127), argb(255, 255, 255)]),
        ("PPM_P2", b"P2\n2 1\n4\n0 4\n", [argb(0, 0, 0), argb(255, 255, 255)]),
    ]


def c_bytes(name, data):
    return f"static const unsigned char {name}[] = {{{', '.join(str(b) for b in data)}}};\n"


def main():
    vecs = png_vectors() + bmp_vectors() + ppm_vectors()
    out = ["/* generated by tests/unit/gen_image_vectors.py */\n"]
    for name, data, pixels in vecs:
        out.append(c_bytes(name, data))
        out.append(f"static const unsigned {name}_PX[] = {{{', '.join(hex(p) for p in pixels)}}};\n")
    out.append("struct image_vector { const char *name; const unsigned char *data; unsigned size; "
               "const unsigned *px; unsigned npx; };\n")
    out.append("static const struct image_vector IMAGE_VECTORS[] = {\n")
    for name, _, _ in vecs:
        out.append(f'    {{"{name}", {name}, sizeof {name}, {name}_PX, sizeof {name}_PX / 4}},\n')
    out.append("};\n")
    with open(sys.argv[1], "w") as f:
        f.writelines(out)


if __name__ == "__main__":
    main()
