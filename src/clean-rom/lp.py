import struct,hashlib,sys
import os; W=os.environ['WORK']                  # working folder, see README
f=open(W+'/sup/super.bin','rb')
f.seek(4096); g=f.read(4096)
mg,ss=struct.unpack_from('<II',g); assert mg==0x616c4467
mms,slots,lbs=struct.unpack_from('<III',g,40)
print('geom',mms,slots,lbs)
for s in range(slots):
    f.seek(12288+s*mms); h=f.read(mms)
    m,maj,mi,hs=struct.unpack_from('<IHHI',h)
    if m!=0x414C5030: print('slot',s,'no'); continue
    ts=struct.unpack_from('<I',h,44)[0]
    T=h[hs:hs+ts]; hh=bytearray(h[:hs]); hh[12:44]=b'\0'*32
    print('slot',s,'v%d.%d'%(maj,mi),'hdr ok',hashlib.sha256(hh).digest()==h[12:44],'tab ok',hashlib.sha256(T).digest()==h[48:80])
    d=[struct.unpack_from('<III',h,80+12*i) for i in range(4)]
    P=[struct.unpack_from('<36sIIII',T,d[0][0]+i*d[0][2]) for i in range(d[0][1])]
    E=[struct.unpack_from('<QIQI',T,d[1][0]+i*d[1][2]) for i in range(d[1][1])]
    G=[struct.unpack_from('<36sIQ',T,d[2][0]+i*d[2][2]) for i in range(d[2][1])]
    B=[struct.unpack_from('<QIIQ36sI',T,d[3][0]+i*d[3][2]) for i in range(d[3][1])]
    if s: continue
    print('groups',[(x[0].rstrip(b'\0'),x[1],x[2]) for x in G]); print('blk',B)
    for p in P:
        n=p[0].rstrip(b'\0').decode(); ex=E[p[2]:p[2]+p[3]]; print(n,'attr',p[1],'grp',p[4],ex,'size',sum(e[0] for e in ex)*512)
        if '-x' in sys.argv:
            o=open(W+'/sup/%s.img'%n,'wb')
            for e in ex:
                assert e[1]==0; f.seek(e[2]*512); left=e[0]*512
                while left: b=f.read(min(left,1<<24)); o.write(b); left-=len(b)
