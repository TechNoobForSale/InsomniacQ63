"""Point an ART profile (version 010) at patched dex files: only the stored checksums change."""
import struct
import sys
import zipfile
import zlib


def crcs(jar):
    r = {}
    for i in zipfile.ZipFile(jar).infolist():
        if i.filename.startswith("classes") and i.filename.endswith(".dex"):
            r[i.filename] = (i.CRC, struct.unpack_from("<I", zipfile.ZipFile(jar).read(i), 0x58)[0])
    return r


def retarget(src, dst, old, new):
    b = open(src, "rb").read()
    assert b[:8] == b"pro\x00010\x00"
    us, cs = struct.unpack_from("<II", b, 9)
    raw = bytearray(zlib.decompress(b[17:17 + cs]))
    assert len(raw) == us and 17 + cs == len(b)
    jar = old.split("/")[-1]
    a, c = crcs(old), crcs(new)
    for k in a:
        assert a[k][1] == c[k][1]
        # header of one dex file: ... checksum, method count, then its key
        key = jar + ("" if k == "classes.dex" else "!" + k)
        pat = struct.pack("<II", *a[k]) + key.encode()
        assert raw.count(pat) == 1, (k, raw.count(pat))
        p = raw.index(pat)
        assert struct.unpack_from("<H", raw, p - 8)[0] == len(key)
        struct.pack_into("<I", raw, p, c[k][0])
        print(key, "%08x -> %08x" % (a[k][0], c[k][0]))
    z = zlib.compress(bytes(raw), 9)
    open(dst, "wb").write(b[:9] + struct.pack("<II", us, len(z)) + z)


if __name__ == "__main__":
    retarget(*sys.argv[1:])
