#!/usr/bin/env python3
"""Puts q63ram.bin into the phone's own preloader. Every place is checked against the stock bytes first.

usage: mkpl.py boot0.bin out.bin                       stock speed built in, other speeds only when Android asks
       mkpl.py boot0.bin out.bin 2444 1290 [timing]    this speed (MT/s) and RAM supply (mV) from power on;
                                                       timing: tight (default), loose or looser
boot0.bin is a full 4 MB backup of mmcblk0boot0 of this exact firmware. Run build.sh before.
"""
import sys,os,struct,hashlib
if len(sys.argv) not in (3,5,6): sys.exit(__doc__)
HERE=os.path.dirname(os.path.abspath(__file__))
src,out=sys.argv[1:3]; blob=os.path.join(HERE,'q63ram.bin'); elfsyms=os.path.join(HERE,'q63ram.sym')
def request(mt,mv,timing):
    n=round(mt/26); v=(mv-1220)//10; assert 72<=n<=104 and 0<=v<=7,'1872 to 2704 MT/s, 1220 to 1290 mV'
    r=0xa<<24|1<<22|n<<15|v<<9|('loose','looser','tight').index(timing)<<7
    c=r&~(3<<22); c^=c>>16; c^=c>>8; c^=c>>4                     # same checksum as in q63ram.c
    return r|((c^5)&15)<<1
default=request(int(sys.argv[3]),int(sys.argv[4]),sys.argv[5] if len(sys.argv)>5 else 'tight') if len(sys.argv)>3 else 0
STOCK='98b4a1ce75e31f2a68edbee419ebffc7524bce895c20d38edafc3fe4a1fd2255'
d=bytearray(open(src,'rb').read()); assert hashlib.sha256(d).hexdigest()==STOCK,'not this phone\'s preloader'
sym={l.split()[2]:int(l.split()[0],16) for l in open(elfsyms) if len(l.split())==3}
off=lambda a:0x800+a-0x200f10
def put(a,old,new):
    o=off(a); assert bytes(d[o:o+len(old)])==old,(hex(a),bytes(d[o:o+len(old)]).hex()); assert len(old)==len(new); d[o:o+len(new)]=new
def bl(at,to):
    o=((to&~1)-(at+4))&0x1ffffff; s=o>>24&1; j1=(o>>23&1)^s^1; j2=(o>>22&1)^s^1
    return struct.pack('<HH',0xf000|s<<10|(o>>12&0x3ff),0xd000|j1<<13|j2<<11|(o>>1&0x7ff))
def movw(rd,i): return struct.pack('<HH',0xf240|(i>>11&1)<<10|i>>12,(i>>8&7)<<12|rd<<8|i&0xff)
b=bytearray(open(blob,'rb').read())
n=sym['q63_default']-0x209000; assert b[n:n+4]==struct.pack('<I',0x5136d3f0); b[n:n+4]=struct.pack('<I',default)
assert 0x209000+len(b)<=0x20b800
o=off(0x209000); d[o:o+len(b)]=b
put(0x21af26,bl(0x21af26,0x2193c8),bl(0x21af26,sym['q63_first']))
put(0x21af36,bl(0x21af36,0x2193c8),bl(0x21af36,sym['q63_second']))
# the stock start also writes the clock mode flag of a try back to 0 (its value after a cold start)
put(0x205e5c,movw(2,0x102f),movw(2,0x103f))
put(0x205e78,movw(2,0x102f),movw(2,0x103f))
# the signature block holds the SHA-256 of the image (256 bytes of RSA follow, only used with secure boot, which is off here)
L=0x3c1a0; S=0x66c; h=lambda x:hashlib.sha256(bytes(x[0x800:0x800+L-S])).digest(); at=0x800+L-S+1356
stock=open(src,'rb').read(); assert stock[at:at+32]==h(stock) and at+32+256==0x800+L
d[at:at+32]=h(d); assert d[at:at+32]==h(d)
open(out,'wb').write(d)
a=open(src,'rb').read(); n=[i for i in range(len(a)) if a[i]!=d[i]]
print(out,len(d),'sha256',hashlib.sha256(d).hexdigest()); print('changed bytes',len(n),'from',hex(min(n)),'to',hex(max(n)))
