"""The changed preloader against the original, in the emulator (about 10 s per start).

usage: PRELOADER=boot0.bin check.py new.bin           normal start, speeds 1872 to 2600, going back to stock, errors
new.bin is an image without a built-in speed (mkpl.py boot0.bin new.bin).
"""
import sys
from model import *
NEW=sys.argv[1]
wdt=lambda r:0x10007000<=r<0x10008000
writes=lambda e:[(x[1],x[2]) for x in e.log]
q63=lambda e:[p for p in e.prints if 'Q63' in p]
left=lambda e:{k:v for k,v in e.r.items() if not wdt(k)}
a=run(STOCK); b=run(NEW)
print('normal start: %d register writes, identical: %s, same voltages: %s'%(len(a.log),writes(a)==writes(b),a.volt==b.volt),flush=True)
warm=run(STOCK,regs=left(a))       # stock after stock without power off, to compare with stock after a try
for n in (72,82,92,94,96,100):
    t=run(NEW,req(n,timing=2 if n>=92 else 0)); o=lambda x,s=0:reg(t,0,x,s)
    ok=t.done and not t.err and t.reset is None
    print(n*26,'MT/s:','trained' if ok else 'PROBLEM %s %s'%(t.err,t.reset),'| gate %d/%d/%d/%d = %.2f (strobe at %.2f)'%(o(0xa00)&15,o(0xa24)&7,o(0xa28)&7,o(0xa04)&31,(o(0xa00)&15)*4+(o(0xa24)&7)*8+(o(0xa28)&7)+(o(0xa04)&31)/32,t.model.G(t,0)),'| data latency',o(0x844)&31,'| MR2 %02x'%t.mr2[0],'| timings',' '.join('%08x'%o(0x800+4*i) for i in range(6)),flush=True)
    if n in (72,94):
        r=run(NEW,t.r[0x10007024],t.r[0x10007020],regs=left(t))
        print('   next start:',q63(r)[0],'| registers different from the original after a reboot:',[hex(k) for k in set(warm.r)|set(r.r) if warm.r.get(k,0)!=r.r.get(k,0) and not wdt(k)],flush=True)
class Bad(H):
    """one wrong bit in the controller's own memory test"""
    n=0
    def read(s,e,a,v):
        x=H.read(s,e,a,v)
        if a==0x1022C124 and e.r[0x10007020]>>16&0xff==0x20:
            s.n+=1
            if s.n==200: return 0x100
        return x
t=run(NEW,req(82),model=Bad()); print('one wrong bit: reset',t.reset,'|',q63(t)[-1])
n=run(NEW,t.r[0x10007024],t.r[0x10007020],regs=left(t)); print('   next start:',q63(n)[0],'| stock voltages:',n.volt==a.volt)
