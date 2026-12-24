"""A simple LPDDR3 chip and controller for emu.py.

It answers the training's questions: where the clock edge is, which command delays work, where the read strobe comes, which data latency
is enough. The place of the read strobe (gate) is the line through the values that the real phone trained at 1866 and 1600 MT/s (at 1200 it is
0.34 of a transfer away from the phone's own value).
"""
import math,os,sys
from emu import *
STOCK=os.environ.get('PRELOADER','boot0.bin')
def ck(v):
    v&=0x0fffffe0&~(3<<22); v^=v>>16; v^=v>>8; v^=v>>4; return (v^5)&15
def req(n,state=1,vcore=0,vdram=0,timing=0,div4=0,hyst=0):
    v=0xC0000000|0xa<<24|state<<22|n<<15|vcore<<12|vdram<<9|timing<<7|div4<<6|hyst<<5
    return v|ck(v)<<1
class M:
    def read(s,e,a,v):
        if a in (0x1022C120,0x10234120): return 1
        if a in (0x1022C088,0x10234088): return 0xffffffff
        return v
    def write(s,e,a,v): pass
class H(M):
    """a simple chip: write leveling edge at 35, CA window 3..57, gate window around the place projected from the phone's own trained values"""
    def __init__(s,shift=0.0,errs=None): s.shift=shift; s.errs=errs; s.g=[]; s.maxt=0
    def pos(s,e,ch):
        ao=(0x1022a000,0x10232000)[ch]; ph=(0x10228000,0x10230000)[ch]
        rk=struct.unpack('<I',bytes(e.u.mem_read(e.p+0xc,4)))[0]&1; o=0x100*rk
        big=e.r.get(ao+0xa24+o,0)&7; small=e.r.get(ao+0xa28+o,0)&7; fine=e.r.get(ao+0xa04+o,0)&0x1f
        inc=e.r.get(ao+0xa00,0)&15; s.dbg=(big,small,fine,inc)
        return big*8+small+fine/32+4*inc
    def f(s,e,ch):
        ph=(0x10228000,0x10230000)[ch]; n=e.r.get(ph+0xd94,0)>>24
        mid=e.r.get(ph+0xc18,0)>>26&1
        return n*26/2 if mid else n*26/4
    def G(s,e,ch):
        f=s.f(e,ch); rl={0x18:10,0x1a:12,0x1c:14,0x1e:16}.get(e.mr2[ch],14)
        return 2*rl+4.78+0.00707*(f-933)+s.shift
    def dat(s,e,ch):
        have=e.r.get((0x1022a000,0x10232000)[ch]+0x844,0)&31
        return 0 if have>=math.ceil(s.G(e,ch)/4+8.8) else 0xffffffff
    def read(s,e,a,v):
        if a in (0x1022E180,0x10236180): return 0xffffffff if e.r.get(0x10230fc4,0)>>24>=35 else 0
        for ch in (0,1):
            if a in (0x1022c408+0x8000*ch,0x1022c40c+0x8000*ch):
                d=s.pos(e,ch)-s.G(e,ch); s.g.append((ch,round(s.f(e,ch)),round(s.pos(e,ch),2),round(s.G(e,ch),2))); return 0x23232323 if -1<d<1 else 0
            if a in (0x1022e198+0x8000*ch,0x1022e19c+0x8000*ch):
                d=s.pos(e,ch)-s.G(e,ch); return 0x30000 if -1<d<0 else 0x10000 if 0<=d<1 else 0
            if a==0x1022C124+0x8000*ch: return s.dat(e,ch)|(s.errs(s,e,ch) if s.errs else 0)
        return M.read(s,e,a,v)
def ca(u,a,n,e):
    d=u.reg_read(UC_ARM_REG_R4); u.reg_write(UC_ARM_REG_LR,1 if 3<=d<=57 else 0)
def mrw(u,a,n,e):   # 0x2057c8(p, register, value)
    p=u.reg_read(UC_ARM_REG_R0)
    r,v=u.reg_read(UC_ARM_REG_R1),u.reg_read(UC_ARM_REG_R2); ch=struct.unpack('<I',bytes(u.mem_read(p+4,4)))[0]
    e.mr.append((ch,r,v))
    e.p=p
    if r==2: e.mr2[ch]=v&0x7f
def run(path,rq=0,sr=0,regs=None,model=None,verbose=False,sec=100):
    e=PL(path,rq,regs,sr,model or H(),verbose); e.idx=4; e.mr=[]; e.mr2=[0,0]
    e.u.hook_add(UC_HOOK_CODE,ca,e,0x20f0e2,0x20f0e2); e.u.hook_add(UC_HOOK_CODE,mrw,e,0x2057c8,0x2057c8)
    return e.run(maxsec=sec)
def reg(e,ch,o,s=0,phy=False): return e.r.get(((0x10228000,0x10230000) if phy else (0x1022a000,0x10232000))[ch]+o+(0x500 if phy else 0x600)*s,0)
