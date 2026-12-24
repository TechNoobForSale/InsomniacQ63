"""Runs the RAM start of the MT6763T preloader in Unicorn, with a register model. Every register write is logged.

The code runs unchanged. Replaced are only: printing, delays, the power chip, the reset and the RAM identification.
"""
import sys,struct,time,collections
from unicorn import *
from unicorn.arm_const import *
BASE=0x200f10
class PL:
    def __init__(s,path,req=0,regs=None,stepreg=0,win=None,verbose=False):
        f=open(path,'rb').read(); s.img=f[0x800:0x800+0x3c1a0]; s.v=verbose
        u=s.u=Uc(UC_ARCH_ARM,UC_MODE_THUMB); u.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A15) if hasattr(u,'ctl_set_cpu_model') else None
        u.mem_map(0x100000,0x20000); u.mem_map(0x200000,0x50000); u.mem_write(BASE,s.img)
        u.mem_map(0x40000000,0x100000); u.mem_map(0x50000000,0x100000); u.mem_map(0xd0000000,0x100000)
        s.r=dict(regs or {}); s.r[0x10007024]=req; s.r[0x10007020]=stepreg
        s.log=[]; s.prints=[]; s.volt=[]; s.us=0; s.reset=None; s.reads=collections.Counter(); s.wdt=[]; s.code=set()
        s.model=win
        u.mmio_map(0x10000000,0x2000000,lambda u,o,n,d:s.rd(0x10000000+o,n),None,lambda u,o,n,v,d:s.wr(0x10000000+o,n,v),None)
        s.stubs={0x226ab0:s.pr,0x2292a0:s.delay,0x22391c:s.setv,0x223888:s.ret0,0x22392c:s.ret0,0x2254d4:s.pmicw,0x2262f0:s.pmicr,
                 0x219fbc:s.mdl,0x223914:s.ret0,0x2270fa:s.ret1,0x227114:s.ret0,0x227168:s.ret0,0x21ac44:s.ret3,0x21df98:s.ret0,0x22af54:s.rst,0x225018:s.asrt}
        for a in s.stubs: u.hook_add(UC_HOOK_CODE,s.stub,begin=a,end=a)
        u.hook_add(UC_HOOK_MEM_INVALID,s.bad)
        u.reg_write(UC_ARM_REG_SP,0x11b000); s.err=None
    def bad(s,u,t,a,n,v,d):
        s.err='bad access %x at %x lr %x'%(a,u.reg_read(UC_ARM_REG_PC),u.reg_read(UC_ARM_REG_LR)); return False
    def stub(s,u,a,n,d):
        r=[u.reg_read(x) for x in (UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3)]
        x=s.stubs[a](r)
        if x is not None: u.reg_write(UC_ARM_REG_R0,x&0xffffffff)
        u.reg_write(UC_ARM_REG_PC,u.reg_read(UC_ARM_REG_LR))
    def ret0(s,r): return 0
    def ret1(s,r): return 1
    def ret3(s,r): return 3
    def mdl(s,r): return s.idx
    def delay(s,r): s.us+=r[0]
    def setv(s,r): s.volt.append(('set',r[1],r[2]))
    def pmicw(s,r): s.volt.append(('pmic',r[0],r[1],r[2]))
    def pmicr(s,r): s.u.mem_write(r[1],b'\0\0\0\0'); return 0
    def rst(s,r): s.reset=r[0]; s.u.emu_stop()
    def asrt(s,r): s.err='assert %s:%d'%(s.str(r[0]),r[1]); s.u.emu_stop()
    def str(s,a):
        b=bytes(s.u.mem_read(a,200)); return b[:b.index(0)].decode('latin1') if 0 in b else repr(b)
    def pr(s,r):
        f=s.str(r[0]); a=r[1:]; sp=s.u.reg_read(UC_ARM_REG_SP); a+=list(struct.unpack('<8I',bytes(s.u.mem_read(sp,32))))
        out='';i=0
        import re
        def sub(m):
            nonlocal i
            v=a[i];i+=1
            c=m.group(0)[-1]
            return s.str(v) if c=='s' else '%x'%v if c in'xXp' else '%d'%v
        try: t=re.sub(r'%[-0-9l]*[a-zA-Z]',sub,f)
        except Exception as e: t=f
        s.prints.append(t.strip()); 
        if s.v: print('   |',t.strip())
    def rd(s,a,n):
        s.reads[a]+=1
        v=s.r.get(a&~3,0)
        if s.model: v=s.model.read(s,a&~3,v)
        if s.v=='t': print('R',hex(a),hex(v))
        return (v>>(8*(a&3)))&((1<<(8*n))-1)
    def wr(s,a,n,v):
        w=a&~3
        if n!=4:
            sh=8*(a&3);m=((1<<(8*n))-1)<<sh; v=(s.r.get(w,0)&~m)|((v<<sh)&m)
        if 0x10007000<=a<0x10008000: s.wdt.append((a,v))
        else: s.log.append((s.u.reg_read(UC_ARM_REG_LR),w,v))
        s.r[w]=v
        if s.model: s.model.write(s,w,v)
    def run(s,start=0x21adb4,limit=0,maxsec=300):
        STOP=0x100f00
        s.u.reg_write(UC_ARM_REG_LR,STOP|1)
        t=time.time()
        try: s.u.emu_start(start|1,STOP,timeout=int(maxsec*1e6),count=limit)
        except UcError as e:
            if s.err is None: s.err=str(e)+' pc %x'%s.u.reg_read(UC_ARM_REG_PC)
        s.pc=s.u.reg_read(UC_ARM_REG_PC); s.t=time.time()-t
        s.done=s.pc==STOP
        return s
