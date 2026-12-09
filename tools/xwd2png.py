#!/usr/bin/env python3
"""XWD (ZPixmap, 24/32 бит на точку) -> PNG без зависимостей: tools/xwd2png.py in.xwd out.png

Снимок окна `xwd -id <окно>` (tools/test-webform-live.sh) в PNG для журнала."""
import struct, sys, zlib

d = open(sys.argv[1], 'rb').read()
h = struct.unpack('>25I', d[:100])
hsize, fmt, w, ht, order, bpp, bpl, ncolors = h[0], h[2], h[4], h[5], h[7], h[11], h[12], h[19]
if fmt != 2 or bpp not in (24, 32):
    sys.exit('xwd2png: нужен ZPixmap 24/32 бит, а здесь формат %d, %d бит' % (fmt, bpp))
px = d[hsize + 12 * ncolors:]
step = bpp // 8
rows = []
for y in range(ht):
    line = px[y * bpl:y * bpl + w * step]
    if order == 0:  # LSBFirst: B G R [X]
        b, g, r = line[0::step], line[1::step], line[2::step]
    else:           # MSBFirst: [X] R G B
        o = step - 3
        r, g, b = line[o::step], line[o + 1::step], line[o + 2::step]
    rgb = bytearray(3 * w)
    rgb[0::3], rgb[1::3], rgb[2::3] = r, g, b
    rows.append(b'\x00' + bytes(rgb))
def chunk(t, b):
    return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xffffffff)
open(sys.argv[2], 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, ht, 8, 2, 0, 0, 0))
    + chunk(b'IDAT', zlib.compress(b''.join(rows), 6)) + chunk(b'IEND', b''))
