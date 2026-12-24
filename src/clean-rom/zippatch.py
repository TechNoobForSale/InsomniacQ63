"""Replace stored zip members in place: same size, same offsets, CRC refreshed."""
import struct
import zlib


class Zip:
    def __init__(self, path):
        self.d = bytearray(open(path, "rb").read())
        self.orig = bytes(self.d)
        e = self.d.rfind(b"PK\5\6")
        n, _, cd = struct.unpack_from("<HII", self.d, e + 10)
        self.m = {}
        for _ in range(n):
            assert self.d[cd:cd + 4] == b"PK\1\2"
            flags, method = struct.unpack_from("<HH", self.d, cd + 8)
            crc, cs, us, nl, xl, cl = struct.unpack_from("<IIIHHH", self.d, cd + 16)
            lo = struct.unpack_from("<I", self.d, cd + 42)[0]
            name = self.d[cd + 46:cd + 46 + nl].decode()
            lnl, lxl = struct.unpack_from("<HH", self.d, lo + 26)
            self.m[name] = (cd, lo, lo + 30 + lnl + lxl, us, method, flags, crc)
            cd += 46 + nl + xl + cl

    def read(self, name):
        cd, lo, off, size, method, flags, crc = self.m[name]
        assert method == 0
        b = bytes(self.d[off:off + size])
        assert zlib.crc32(b) == crc
        return b

    def write(self, name, b):
        cd, lo, off, size, method, flags, crc = self.m[name]
        assert method == 0 and len(b) == size
        new = zlib.crc32(b)
        self.d[off:off + size] = b
        struct.pack_into("<I", self.d, cd + 16, new)
        if flags & 8:
            q = off + size
            if self.d[q:q + 4] == b"PK\7\x08":
                q += 4
            assert struct.unpack_from("<I", self.d, q)[0] == crc
            struct.pack_into("<I", self.d, q, new)
        if struct.unpack_from("<I", self.d, lo + 14)[0] == crc:
            struct.pack_into("<I", self.d, lo + 14, new)
        else:
            assert flags & 8

    def save(self, path):
        assert len(self.d) == len(self.orig)
        open(path, "wb").write(self.d)
