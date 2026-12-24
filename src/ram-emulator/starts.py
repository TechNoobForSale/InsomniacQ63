"""What an image with a built-in speed does at each kind of start.

usage: PRELOADER=boot0.bin starts.py new.bin          new.bin made with: mkpl.py boot0.bin new.bin 2444 1290
"""
import sys
from model import *
IM=sys.argv[1]
D=req(94,vdram=7,timing=2); O=lambda st:(D&~(3<<22))|st<<22; OK=0x513f0000|2444
def off():
    v=0xC0000000|0xa<<24|3<<22; return v|ck(v)<<1
# request register, step register, kind of reset (1 watchdog, 2 software)
cases={'power on':(0,0,0),'good start, reboot':(O(1),OK,2),'early reboot':(O(2),OK,2),'third early reboot':(O(2),OK|2<<12,2),'watchdog':(O(2),OK,1),
 'training error':(O(2),0x51210001,2),'failed before':(O(3),0x51210001,2),'switched off by the user':(off(),OK,2),'crash during a 2496 try':(req(96,vdram=7,timing=2,state=2),0x513f09c0,1),'2392 asked':(req(92,vdram=4,timing=2),0,2)}
for k,(rq,st,w) in cases.items():
    e=PL(IM,rq,None,st,H()); e.idx=4; e.mr=[]; e.mr2=[0,0]
    e.u.mem_write(0x117190,struct.pack('<I',w))
    e.u.hook_add(UC_HOOK_CODE,ca,e,0x20f0e2,0x20f0e2); e.u.hook_add(UC_HOOK_CODE,mrw,e,0x2057c8,0x2057c8)
    b=e.run(maxsec=100); n=b.r[0x10228d94]>>24
    print('%-26s finished %s, %s, RAM supply %s mV'%(k,b.done,'stock' if n==143 else '%d MT/s'%(n*26),[1200+10*v[2] for v in b.volt if v[0]=='pmic'][-1]),flush=True)
