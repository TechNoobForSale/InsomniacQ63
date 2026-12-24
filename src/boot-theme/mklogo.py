#!/usr/bin/env python3
# Put one 720x1612 picture into every brand logo slot of the phone's logo partition image.
# Offsets, sizes, header and certificates of the stock file stay where they are.
import struct, zlib, sys
import zopfli.zlib
from PIL import Image
src, png, out = sys.argv[1:4]
W, H = 720, 1612
SLOTS = [0, 38] + list(range(142, 160))
b = bytearray(open(src, 'rb').read())
magic, dsize = struct.unpack_from('<II', b, 0)
assert magic == 0x58881688 and b[8:12] == b'logo'
P = 512
n, total = struct.unpack_from('<II', b, P)
off = list(struct.unpack_from('<%dI' % n, b, P + 8)) + [total]
im = Image.open(png).convert('RGB')
assert im.size == (W, H), im.size
def raw(h):
    top = (H - h) // 2
    r, g, bl = im.crop((0, top, W, top + h)).split()
    return Image.merge('RGBA', (bl, g, r, Image.new('L', (W, h), 255))).tobytes()
seen = {}
def pack(d):
    if d not in seen:
        best = zopfli.zlib.compress(d, numiterations=5)
        assert zlib.decompress(best) == d
        seen[d] = best
    return seen[d]
for i in SLOTS:
    slot = off[i + 1] - off[i]
    old = zlib.decompress(bytes(b[P + off[i]:P + off[i + 1]]))
    h = len(old) // (W * 4)
    assert h * W * 4 == len(old) and h in (1560, 1612), (i, len(old))
    new = raw(h)
    c = pack(new)
    assert len(c) <= slot, (i, len(c), slot)
    b[P + off[i]:P + off[i + 1]] = c + b'\0' * (slot - len(c))
    print('logo %d: %dx%d, %d of %d bytes' % (i, W, h, len(c), slot))
open(out, 'wb').write(b)
