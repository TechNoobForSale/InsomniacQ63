#!/usr/bin/env python3
# Adds or replaces files in a gzip/plain "newc" cpio ramdisk without touching the other entries.
# usage: mkramdisk.py IN OUT [name=file[:mode]]...      list: mkramdisk.py IN
import sys, gzip, struct, zlib

def read(blob):
    if blob[:2] == b'\x1f\x8b': blob = zlib.decompress(blob, 31)
    o, out = 0, []
    while True:
        assert blob[o:o+6] == b'070701', hex(o)
        h = [int(blob[o+6+8*i:o+14+8*i], 16) for i in range(13)]
        name = blob[o+110:o+110+h[11]-1].decode()
        p = (o + 110 + h[11] + 3) & ~3
        data = blob[p:p+h[6]]
        o = (p + h[6] + 3) & ~3
        if name == 'TRAILER!!!': return out
        out.append([name, h, data])

def write(entries):
    b = bytearray()
    def put(name, h, data):
        h = list(h); h[6] = len(data); h[11] = len(name.encode()) + 1; h[12] = 0
        b.extend(b'070701' + b''.join(b'%08x' % x for x in h) + name.encode() + b'\0')
        b.extend(b'\0' * (-len(b) % 4)); b.extend(data); b.extend(b'\0' * (-len(b) % 4))
    for name, h, data in entries: put(name, h, data)
    put('TRAILER!!!', [0]*4 + [1] + [0]*8, b'')
    return bytes(b)

def add(entries, name, data, mode):
    e = [x for x in entries if x[0] != name]
    ino = max((x[1][0] for x in e), default=300000) + 1
    e.append([name, [ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, 0, 0], data])
    return e

if __name__ == '__main__':
    raw = open(sys.argv[1], 'rb').read(); E = read(raw)
    if len(sys.argv) < 3:
        for n, h, d in E: print('%06o %5d %5d %9d %s' % (h[1], h[2], h[3], len(d), n))
        sys.exit()
    for a in sys.argv[3:]:
        name, f = a.split('=', 1); mode = 0o100644
        if f.count(':'): f, m = f.rsplit(':', 1); mode = 0o100000 | int(m, 8)
        E = add(E, name, open(f, 'rb').read(), mode)
    E.sort(key=lambda x: x[0])                        # directories come before their contents
    b = write(E)
    open(sys.argv[2], 'wb').write(gzip.compress(b, 9, mtime=0) if raw[:2] == b'\x1f\x8b' else b)
