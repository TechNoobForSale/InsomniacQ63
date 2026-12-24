#!/usr/bin/env python3
# InsomniacQ63, stage 1: turns the stock Q63i 4.9.190 kernel image into InsomniacQ63.
# Every place is checked against the stock bytes before it is changed.
import struct, subprocess, sys, tempfile, os, hashlib
BASE = 0xffffff8008080000
STOCK = '4506e900'

# ---- speed steps: (MHz, mV).
# Rows 0-3 are the overclock steps: lowest voltage that passed on the phone with all eight cores loaded, plus a margin.
# 2808 and 2314 get the most the power firmware ever sets (1200 mV): they are the edge of this chip.
# Rows 4-15 are stock speeds as the firmware really runs them, with the stock table voltage of that speed; the phone calibrates them down by itself.
# No speed exists in both clusters: kernel managers find a step by its frequency.
BIG = [(2808, 1200.0), (2704, 1087.5), (2600, 1050.0), (2496, 1018.75),
       (2340, 1118.75), (2236, 1068.75), (2119, 1012.5), (1989, 950.0), (1781, 881.25), (1638, 843.75), (1469, 800.0), (1287, 768.75), (1131, 737.5), (962, 706.25), (767, 656.25), (520, 600.0)]
LIT = [(2314, 1200.0), (2210, 1137.5), (2106, 1087.5), (2002, 1050.0),
       (1794, 1118.75), (1703, 1068.75), (1534, 981.25), (1391, 918.75), (1274, 881.25), (1157, 843.75), (1014, 800.0), (910, 768.75), (806, 737.5), (689, 706.25), (507, 656.25), (338, 600.0)]
assert len({f for f, _ in BIG + LIT}) == 32
CAP = {'LL': 4, 'L': 4}          # row that is allowed at boot = the stock maximum
NAME = '4.9.190-InsomniacQ63'
BUILD = '#2 SMP PREEMPT Thu Dec 24 01:00:00 CET 2026'

img = bytearray(open(sys.argv[1], 'rb').read())
assert hashlib.sha256(img).hexdigest().startswith(STOCK), 'not the stock kernel'
stock = bytes(img)
log = []

def off(a): return a - BASE
def put(o, new, old=None, why=''):
    if old is not None: assert bytes(stock[o:o+len(old)]) == old, (why, hex(o), stock[o:o+len(old)].hex(), old.hex())
    img[o:o+len(new)] = new
    log.append((o, len(new), why))
def u32(o): return struct.unpack_from('<I', stock, o)[0]

LABEL = {}
def asm(addr, text, labels=()):
    import re
    T = sorted(set(re.findall(r'0xffffff80[0-9a-f]{8}', text)))
    for t in T: text = text.replace(t, 'A_' + t)
    with tempfile.TemporaryDirectory() as d:
        s, o, b = d + '/a.s', d + '/a.o', d + '/a.bin'
        open(s, 'w').write('.arch armv8-a+crc\n.text\n' + text + '\n')
        subprocess.check_call(['aarch64-linux-gnu-as', '-o', o, s])
        e = d + '/a.elf'
        subprocess.check_call(['aarch64-linux-gnu-ld', '-Ttext', hex(addr), '--no-check-sections', '-e', '0', *[f'--defsym=A_{t}={t}' for t in T], '-o', e, o], stderr=subprocess.DEVNULL)
        subprocess.check_call(['aarch64-linux-gnu-objcopy', '-O', 'binary', '-j', '.text', e, b])
        if labels:
            for l in subprocess.check_output(['aarch64-linux-gnu-nm', e], text=True).splitlines():
                a, _, n = l.split()
                if n in labels: LABEL[n] = int(a, 16)
        return open(b, 'rb').read()

def code(addr, text, old, why, labels=()):
    new = asm(addr, text, labels)
    put(off(addr), new, struct.pack('<%dI' % len(old), *old) if old else None, why)
    return len(new)

# ---- 1. name
o = 0x14acbbe
put(o, NAME.encode().ljust(65, b'\0'), b'4.9.190'.ljust(65, b'\0'), 'release name')
put(0x14acbff, BUILD.encode().ljust(65, b'\0'), b'#1 SMP PREEMPT Wed Aug 12 13:58:40 CST 2026'.ljust(65, b'\0'), 'build line')

# ---- 2. fake RAM and storage engine
CAVE = 0xffffff80082b6358                       # its write handler, 0x140 bytes that nothing else uses
END = CAVE + 0x140
code(CAVE, 'mov x0, x2\nret', [0xd10103ff, 0xa90157f6], 'fake spec switch: accept and ignore')
DATA = 0xffffff800955e868                       # the two words that held the fake levels, nothing else reads them now
# u8 user[2] (row of scaling_min_freq << 4 | row of scaling_max_freq), u8 heat[2] (from the module's heat guard), u16 wanted[2] (fastest row << 8 | slowest row)
put(off(DATA), struct.pack('<4B2H', 0xf0 | CAP['LL'], 0xf0 | CAP['L'], 0, 0, 0x000f, 0x000f), struct.pack('<2I', 1, 1), 'speed caps, last wanted limits')
code(0xffffff8008267a48, 'b 0xffffff8008267cbc', None, 'statfs: skip the fake storage maths')
code(0xffffff80082b67d0, 'b 0xffffff80082b6878', None, 'meminfo: skip the fake RAM maths')
cave = CAVE + 8
CAVE2, END2 = 0xffffff8008267a4c, 0xffffff8008267cbc     # the storage maths that is skipped now
cave2 = CAVE2

# ---- 3. speed tables
def rows(o, n=16): return [struct.unpack_from('<2I', stock, o + 8*i) for i in range(n)]
def fw(o): return [struct.unpack_from('<4I', stock, o + 16*i) for i in range(16)]
T = {'LL': (0x1511318, 0x15127a0, LIT, 1794000), 'L': (0x1511598, 0x15128a0, BIG, 2340000)}
VOLT = {}
for c, (ko, fo, lad, top) in T.items():
    kr, fr = rows(ko), fw(fo)
    assert kr[0] == (top, 111875) and len(lad) == 16
    real = [r[0] for r in fr]                          # the stock speeds of the firmware, MHz
    v0 = []
    for i, (mhz, mv) in enumerate(lad):
        assert mhz % 13 == 0, mhz
        v = round(mv*100)
        assert (v - 50000) % 625 == 0 and 60000 <= v <= 129375, (mhz, v)
        idx = (v - 50000)//625
        if i >= CAP[c]:                                # never less than stock for the same speed
            need = min(kr[j][1] for j in range(16) if real[j] >= mhz)
            assert v == need, (c, mhz, v, need)
        # PLL settings: keep the oscillator between 1.5 and 3.8 GHz, dividers as in the stock rows
        post, clk = (1, 1) if mhz >= 1500 else (2, 1) if mhz >= 750 else (2, 2) if mhz >= 500 else (2, 4)
        assert 1500 <= mhz*post*clk <= 3800, mhz
        put(ko + 8*i, struct.pack('<2I', mhz*1000, v), None, f'{c} step {i}: {mhz} MHz {v/100} mV')
        put(fo + 16*i, struct.pack('<4I', mhz, idx, post, clk), None, f'{c} firmware step {i}')
        v0.append(v)
    VOLT[c] = v0
    assert lad[10][0]*1000 == kr[10][0] and v0[10] == 80000, 'row 10 is the 0.8 V calibration row'
    assert lad[CAP[c]][0]*1000 == top

# ---- 4. power table of this chip version, same rows
def upower(o, lad, volts, ref_f, top_f, cap=True):
    old = [struct.unpack_from('<QIII6I', stock, o + 48*r) for r in range(16)][::-1]     # now fastest first
    out = []
    for i in range(16):
        f, v = lad[i][0], volts[i] + 25                      # the table rounds up the same way
        dyn = round(old[0][2] * (f/ref_f) * (v/old[0][1])**2)
        # leakage: interpolate by voltage, extend the last slope above the stock maximum
        k = next((j for j in range(1, 16) if old[j][1] <= v), 15)
        a, b = old[k-1], old[k]
        lk = [max(1, round(b[4+t] + (a[4+t]-b[4+t])*(v-b[1])/(a[1]-b[1]))) for t in range(6)]
        out.append((round(1024*f/top_f) if cap else old[i][0], v, dyn, old[i][3], *lk))
    for r, x in enumerate(out[::-1]): put(o + 48*r, struct.pack('<QIII6I', *x), None, 'power table')
    return out
top = BIG[0][0]
UP = {}
for o, lad, c, ref in ((0x1518a18, LIT, 'LL', 1794), (0x1518d90, LIT, 'LL', 1794), (0x1519108, BIG, 'L', 2340), (0x1519480, BIG, 'L', 2340), (0x1519b70, BIG, 'L', 2340)):
    UP[o] = upower(o, lad, VOLT[c], ref, top)

# ---- 5. calibration may lower the stock steps, never the overclock steps
eem = 0xffffff80084bd7a8
n = code(cave, f'''
 ldr w10, [x19, #0x18]
 cmp w10, #1
 b.hi 1f
 mov w11, #{CAP['LL']}
 cbz w10, 0f
 mov w11, #{CAP['L']}
0: cmp w24, w11
 b.lo 2f
1: cmp w9, w8
 csel w8, w9, w8, lo
2: b {eem + 8:#x}''', None, 'calibration cave')
code(eem, f'b {cave:#x}', [0x6b08013f], 'calibration hook')
cave += n

# ---- 6. boot at stock speed
put(off(0xffffff8009593178 + 0x4c), struct.pack('<I', CAP['LL']), struct.pack('<I', 0), 'cpufreq limit LL')
put(off(0xffffff8009593178 + 0x68 + 0x4c), struct.pack('<I', CAP['L']), struct.pack('<I', 0), 'cpufreq limit L')
n = code(cave, f'''
 mov x9, #0xf
 movk x9, #{CAP['LL']}, lsl #16
 movk x9, #0xf, lsl #32
 movk x9, #{CAP['L']}, lsl #48
 str x9, [x19, #0x320]
 ret''', None, 'firmware limit cave')
code(0xffffff8009166e1c, f'bl {cave:#x}', None, 'firmware limit hook')
cave += n
# The firmware gets the lower one of the wanted limit and the cap of its cluster.
# The cap always follows the maximum speed of the cpufreq policy (scaling_max_freq), so a kernel manager's slider unlocks the new steps.
n = code(cave2, f'''
set_min_max:                    // w0 cluster, w1 slowest row, w2 fastest row
 adrp x9, D
 add x9, x9, :lo12:D
 orr w10, w1, w2, lsl #8
 add x11, x9, #4
 strh w10, [x11, w0, uxtw #1]
apply:                          // w0 cluster
 adrp x8, CSRAM
 ldr x8, [x8, :lo12:CSRAM]
 cbz x8, 2f
 add x8, x8, #0x320
 adrp x9, D
 add x9, x9, :lo12:D
 add x11, x9, #4
1: ldrh w10, [x11, w0, uxtw #1]
 ldrb w16, [x9, w0, uxtw]       // user: floor << 4 | cap
 add x15, x9, #2
 ldrb w14, [x15, w0, uxtw]      // heat
 and w12, w16, #0xf
 cmp w14, w12
 csel w12, w14, w12, hi
 and w1, w10, #0xff
 lsr w2, w10, #8
 cmp w1, w16, lsr #4
 b.ls 8f
 lsr w1, w16, #4
8: cmp w2, w12
 csel w2, w2, w12, hs
 cmp w1, w2
 csel w1, w1, w2, hs
 orr w1, w1, w2, lsl #16
 str w1, [x8, w0, uxtw #2]
 dsb sy
 ldrh w13, [x11, w0, uxtw #1]   // somebody else changed it meanwhile: once more
 ldrb w12, [x9, w0, uxtw]
 ldrb w15, [x15, w0, uxtw]
 cmp w13, w10
 ccmp w12, w16, #0, eq
 ccmp w15, w14, #0, eq
 b.ne 1b
2: mov w0, wzr
 ret
verify:                         // x0 policy, x1 speed table
 stp x29, x30, [sp, #-0x20]!
 mov x29, sp
 stp x19, x20, [sp, #0x10]
 mov x19, x0
 mov x20, x1
 bl 0xffffff80089e1090
 cbnz w0, 5f
 ldr w0, [x19, #0x1c]
 lsr w0, w0, #2
 cmp w0, #1
 b.hi 4f
 add x13, x20, #188             // speed of the slowest row
 ldr w9, [x19, #0x38]
 mov w10, wzr
3: ldr w12, [x20, #8]
 cmp w12, w9
 b.ls 6f
 add x20, x20, #12
 add w10, w10, #1
 cmp w10, #15
 b.lo 3b
6: mov w11, #15                   // the floor: slowest row that isn't below the policy minimum, never above the cap
 ldr w9, [x19, #0x34]
7: cmp w11, w10
 b.ls 9f
 ldr w12, [x13], #-12
 cmp w12, w9
 b.hs 9f
 sub w11, w11, #1
 b 7b
9: ldr x9, [x19, #GOV]            // the performance governor holds the top speed
 adrp x12, PERFGOV
 add x12, x12, :lo12:PERFGOV
 cmp x9, x12
 csel w11, w10, w11, eq
 orr w10, w10, w11, lsl #4
 adrp x9, D
 add x9, x9, :lo12:D
 strb w10, [x9, w0, uxtw]
 bl apply
4: mov w0, wzr
5: ldp x19, x20, [sp, #0x10]
 ldp x29, x30, [sp], #0x20
 ret'''.replace('D\n', f'{DATA:#x}\n').replace('CSRAM', '0xffffff800979cda0').replace('PERFGOV', '0xffffff80096340f8').replace('GOV', '0x50'), None, 'speed cap cave', labels=('set_min_max', 'apply', 'verify'))
code(0xffffff80084bc14c, f"b {LABEL['set_min_max']:#x}", [u32(off(0xffffff80084bc14c))], 'speed cap: firmware limits')
code(0xffffff80084b90ec, f"bl {LABEL['verify']:#x}", None, 'speed cap: follows the policy maximum')
cave2 += n

# the calibration hardware takes speeds in percent of a fixed one, keep the new steps in its normal range
n = code(cave2, f'''
 udiv w8, w9, w8
 mov w9, #107
 cmp w8, w9
 csel w8, w8, w9, lo
 b 0xffffff80084c18cc''', None, 'percent cave')
code(0xffffff80084c18c8, f'b {cave2:#x}', [0x1ac80928], 'percent limit')
cave2 += n

# ---- 7. no hidden single core turbo, the new steps replace it
code(0xffffff80084bcef0, 'mov w3, wzr', None, 'turbo flag off')

# ---- 8. load tracking relative to the allowed maximum, so stock speed feels like stock
code(0xffffff80089dbeb8, 'ldr w22, [x20, #0x38]', None, 'freq scale')
code(0xffffff80089dbfcc, 'ldr w9, [x20, #0x38]', None, 'max freq scale')

assert cave <= END and cave2 <= END2, (hex(cave), hex(cave2))
open(sys.argv[2], 'wb').write(img)
if len(sys.argv) > 3 and sys.argv[3].endswith('.h'):       # what the module has to know
    w = struct.unpack_from('<8I', img, off(LABEL['apply']))
    open(sys.argv[3], 'w').write('#define Q63_DATA 0x%xULL\n#define Q63_APPLY 0x%xULL\n#define Q63_APPLY_CODE { %s }\n#define Q63_STOCK_ROW %d\n' % (DATA, LABEL['apply'], ', '.join('0x%08x' % x for x in w), CAP['L']))
if '-v' in sys.argv:
    for o, l, w in log: print(hex(BASE+o), l, w)
print('caves used', hex(cave - CAVE), 'of 0x140,', hex(cave2 - CAVE2), 'of', hex(END2 - CAVE2) + '; changed bytes', sum(a != b for a, b in zip(stock, img)), 'sha', hashlib.sha256(img).hexdigest()[:16])
