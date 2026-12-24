"""In-place edits of dex files: same size, same indices, checksums refreshed."""
import hashlib
import struct
import zlib

# instruction length in 16-bit units, by opcode
_LEN = [1] * 256
for _r, _n in (((0x02, 0x02), 2), ((0x03, 0x03), 3), ((0x05, 0x05), 2), ((0x06, 0x06), 3), ((0x08, 0x08), 2),
               ((0x09, 0x09), 3), ((0x13, 0x13), 2), ((0x14, 0x14), 3), ((0x15, 0x16), 2), ((0x17, 0x17), 3),
               ((0x18, 0x18), 5), ((0x19, 0x1a), 2), ((0x1b, 0x1b), 3), ((0x1c, 0x1c), 2), ((0x1f, 0x20), 2),
               ((0x22, 0x23), 2), ((0x24, 0x26), 3), ((0x29, 0x29), 2), ((0x2a, 0x2c), 3), ((0x2d, 0x3d), 2),
               ((0x44, 0x6d), 2), ((0x6e, 0x72), 3), ((0x74, 0x78), 3), ((0x90, 0xaf), 2), ((0xd0, 0xe2), 2),
               ((0xfa, 0xfb), 4), ((0xfc, 0xfd), 3), ((0xfe, 0xff), 2)):
    for _o in range(_r[0], _r[1] + 1):
        _LEN[_o] = _n


class Dex:
    def __init__(self, data):
        self.d = bytearray(data)
        self.orig = bytes(data)
        assert self.d[:4] == b"dex\n"
        (self.sn, self.so, self.tn, self.to, self.pn, self.po, self.fn, self.fo, self.mn, self.mo, self.cn,
         self.co) = struct.unpack_from("<12I", self.d, 0x38)
        self.strings = [self._str(i) for i in range(self.sn)]
        self.types = [self.strings[self.u32(self.to + 4 * i)] for i in range(self.tn)]

    def u16(self, o):
        return struct.unpack_from("<H", self.d, o)[0]

    def u32(self, o):
        return struct.unpack_from("<I", self.d, o)[0]

    def leb(self, o):
        r = s = 0
        while True:
            b = self.d[o]
            o += 1
            r |= (b & 127) << s
            s += 7
            if b < 128:
                return r, o

    def _str(self, i):
        _, o = self.leb(self.u32(self.so + 4 * i))
        return self.d[o:self.d.index(b"\0", o)].decode("utf8", "replace")

    def _proto(self, i):
        _, ret, par = struct.unpack_from("<III", self.d, self.po + 12 * i)
        a = ""
        if par:
            a = "".join(self.types[self.u16(par + 4 + 2 * k)] for k in range(self.u32(par)))
        return "(%s)%s" % (a, self.types[ret])

    def method_name(self, i):
        c, p, n = struct.unpack_from("<HHI", self.d, self.mo + 8 * i)
        return "%s->%s%s" % (self.types[c], self.strings[n], self._proto(p))

    def field_name(self, i):
        c, t, n = struct.unpack_from("<HHI", self.d, self.fo + 8 * i)
        return "%s->%s:%s" % (self.types[c], self.strings[n], self.types[t])

    def string(self, s):
        return self.strings.index(s)

    def method(self, name):
        for i in range(self.mn):
            if self.method_name(i) == name:
                return i
        raise KeyError(name)

    def field(self, name):
        for i in range(self.fn):
            if self.field_name(i) == name:
                return i
        raise KeyError(name)

    def code(self, name):
        """offset and length (units) of a method's instructions"""
        cls = name.split("->")[0]
        for i in range(self.cn):
            b = self.co + 32 * i
            if self.types[self.u32(b)] != cls:
                continue
            o = self.u32(b + 24)
            n = []
            for _ in range(4):
                v, o = self.leb(o)
                n.append(v)
            for _ in range(n[0] + n[1]):
                _, o = self.leb(o)
                _, o = self.leb(o)
            for cnt in n[2:]:
                idx = 0
                for _ in range(cnt):
                    v, o = self.leb(o)
                    idx += v
                    _, o = self.leb(o)
                    c, o = self.leb(o)
                    if c and self.method_name(idx) == name:
                        return c + 16, self.u32(c + 12), self.u16(c)
        raise KeyError(name)

    def insns(self, name):
        """list of (unit offset, opcode, units)"""
        o, n, _ = self.code(name)
        r = []
        p = 0
        while p < n:
            w = self.u16(o + 2 * p)
            if w in (0x100, 0x200, 0x300):
                q = o + 2 * p
                sz = self.u16(q + 2)
                k = {0x100: sz * 2 + 4, 0x200: sz * 4 + 2}.get(w)
                if k is None:
                    k = (self.u32(q + 4) * sz + 1) // 2 + 4
                r.append((p, w, k))
            else:
                k = _LEN[w & 255]
                r.append((p, w & 255, k))
            p += k
        assert p == n, (name, p, n)
        return r

    def body(self, name, units, ret):
        """replace a whole method body; the rest becomes nops, closed by `ret`"""
        o, n, _ = self.code(name)
        assert len(units) < n or len(units) == n, (name, len(units), n)
        w = list(units) + [0] * (n - len(units))
        if len(units) < n:
            w[-1] = ret
        struct.pack_into("<%dH" % n, self.d, o, *w)

    def put(self, name, at, units):
        """overwrite whole instructions starting at unit offset `at`"""
        ins = {p: k for p, _, k in self.insns(name)}
        o, _, _ = self.code(name)
        p = at
        while p < at + len(units):
            assert p in ins, (name, p)
            p += ins[p]
        w = list(units) + [0] * (p - at - len(units))
        struct.pack_into("<%dH" % len(w), self.d, o + 2 * at, *w)

    def rename_string(self, old, new):
        """same length, and the sorted order of the table must still hold"""
        i = self.string(old)
        assert len(old) == len(new) and new.isascii() and new not in self.strings
        assert self.strings[i - 1] < new < self.strings[i + 1], (self.strings[i - 1], new, self.strings[i + 1])
        _, o = self.leb(self.u32(self.so + 4 * i))
        self.d[o:o + len(new)] = new.encode()
        self.strings[i] = new
        return i

    def finish(self):
        assert len(self.d) == len(self.orig)
        self.d[12:32] = hashlib.sha1(self.d[32:]).digest()
        struct.pack_into("<I", self.d, 8, zlib.adler32(self.d[12:]) & 0xffffffff)
        return bytes(self.d)
