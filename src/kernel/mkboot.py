#!/usr/bin/env python3
# packs a kernel Image (and optionally another ramdisk) into a copy of an existing boot image, header v2
import struct, sys, zlib, hashlib, subprocess
def pages(n, ps): return (n + ps - 1)//ps*ps
def parse(d):
    assert d[:8] == b'ANDROID!'
    ks, ka, rs, ra, ss, sa, ta, ps, hv, ov = struct.unpack_from('<10I', d, 8)
    dts = struct.unpack_from('<I', d, 1648)[0]
    assert hv == 2 and ps == 2048 and ss == 0 and struct.unpack_from('<I', d, 1632)[0] == 0
    ko = ps; ro = ko + pages(ks, ps); do = ro + pages(rs, ps)
    return dict(kernel=d[ko:ko+ks], ramdisk=d[ro:ro+rs], dtb=d[do:do+dts], end=do + pages(dts, ps))
def split(k):
    o = zlib.decompressobj(31); im = o.decompress(k)
    return im, o.unused_data                       # Image, appended device tree
def gz(im):
    p = subprocess.run(['gzip', '-9', '-n', '-c'], input=im, stdout=subprocess.PIPE, check=True).stdout
    assert p[:10].hex() == '1f8b0800000000000203', p[:10].hex()
    return p
def build(base, image, ramdisk=None):
    d = bytearray(base); P = parse(base); ps = 2048
    im, dt = split(P['kernel']); assert len(im) == len(image) and dt[:4] == b'\xd0\x0d\xfe\xed'
    k = gz(image) + dt; r = ramdisk if ramdisk is not None else P['ramdisk']; t = P['dtb']
    body = b''.join(x + bytes(pages(len(x), ps) - len(x)) for x in (k, r, t))
    struct.pack_into('<I', d, 8, len(k)); struct.pack_into('<I', d, 16, len(r))
    h = hashlib.sha1()
    for x in (k, r, b'', b'', t): h.update(x); h.update(struct.pack('<I', len(x)))
    d[576:608] = h.digest() + bytes(12)
    out = bytes(d[:ps]) + body
    # keep the signature block that Magisk also keeps: same block, moved behind the new contents
    f = base[-64:]; assert f[:4] == b'AVBf'
    osz, vo, vs = struct.unpack_from('>3Q', f, 12); blob = base[vo:vo+vs]; assert blob[:4] == b'AVB0'
    at = pages(len(out), 4096); assert at + vs < len(base) - 64
    f = f[:12] + struct.pack('>3Q', at, at, vs) + f[36:]
    out = out + bytes(at - len(out)) + blob
    return out + bytes(len(base) - 64 - len(out)) + f
if __name__ == '__main__':
    base = open(sys.argv[1], 'rb').read(); image = open(sys.argv[2], 'rb').read()
    rd = open(sys.argv[4], 'rb').read() if len(sys.argv) > 4 else None
    out = build(base, image, rd); open(sys.argv[3], 'wb').write(out)
    A, C = parse(base), parse(out)
    im, dt = split(C['kernel'])
    assert im == image and dt == split(A['kernel'])[1] and C['dtb'] == A['dtb'] and C['ramdisk'] == (rd if rd is not None else A['ramdisk'])
    print('kernel', len(C['kernel']), 'ramdisk', len(C['ramdisk']), 'end', hex(C['end']), 'size', len(out), 'sha256', hashlib.sha256(out).hexdigest())
