#!/usr/bin/env python3
# Rewrites the stock throttling profiles (MediaTek .tp files, each character shifted by its column) for a 100 C limit.
# usage: mkthermal.py /vendor/etc/.tp OUTDIR    -> OUTDIR/q63<name> plus the sha1 of each stock file
import sys, hashlib, os
A, N = 0x20, 0x7a - 0x20 + 1
dec = lambda l: ''.join(chr((ord(c) - A - i % 10) % N + A) for i, c in enumerate(l))
enc = lambda l: ''.join(chr((ord(c) - A + i % 10) % N + A) for i, c in enumerate(l))
FILES = ('thermal.conf', '.thermal_policy_00', '.thermal_policy_01', '.thermal_policy_05', '.thermal_meta.conf')
MAX, STEADY, WARM, HOT, EXIT = 100, 80, 60, 70, 8     # chip limit; limit once the board is hot; board from/to; exit below the limit
def edit(text):
    L = [dec(x) for x in text.split('\r\n')]; assert '\r\n'.join(enc(x) for x in L) == text
    k = (MAX - STEADY) * 1000 // (HOT - WARM)
    def after(path, f):
        i = [n for n, x in enumerate(L) if x == path]; assert len(i) == 1, path; L[i[0] + 1] = f(L[i[0] + 1])
    def ctm(old):
        o = old.split(); assert len(o) == 14 and o[0] == '2' and o[1] == '85000'
        return ' '.join(str(x) for x in (1, MAX * 1000, STEADY * 1000, WARM * 1000, HOT * 1000, (MAX - EXIT) * 1000, (STEADY - EXIT) * 1000,
                                         MAX * 1000 + k * WARM, k, (MAX - EXIT) * 1000 + k * WARM, k)) + ' ' + ' '.join(o[11:])
    def cpu(old):
        o = old.split(); assert o[1:4] == ['117000', '0', 'mtktscpu-sysrst'] and o[6] == 'cpu_adaptive_0' and o[9] == 'cpu_adaptive_1'
        o[4], o[7] = str(STEADY * 1000), str(STEADY * 1000 - 1000); return ' '.join(o)
    after('/proc/driver/thermal/clctm', ctm); after('/proc/driver/thermal/tzcpu', cpu)
    return '\r\n'.join(enc(x) for x in L), L
if __name__ == '__main__':
    src, out = sys.argv[1:3]
    for f in FILES:
        raw = open(os.path.join(src, f), 'rb').read(); new, L = edit(raw.decode('latin1'))
        open(os.path.join(out, 'q63' + f), 'wb').write(new.encode('latin1'))
        print(hashlib.sha1(raw).hexdigest(), f)
        if f == 'thermal.conf': print('  ', L[65]); print('  ', L[75])
