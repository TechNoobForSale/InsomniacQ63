import struct,os
def oat(p):
    b=open(p,'rb').read(1<<22 if os.path.getsize(p)>1<<22 else -1)
    i=b.index(b'oat\n170\0')
    # header words after magic+version
    w=struct.unpack_from('<16I',b,i+8)
    j=b.index(b'bootclasspath\0',i); 
    for n in range(8,30):
        sz=struct.unpack_from('<I',b,j-4)[0]; break
    kv=b[j:j+sz].split(b'\0'); d={kv[k].decode():kv[k+1].decode() for k in range(0,len(kv)-1,2)}
    return w,sz,d,struct.unpack_from('<%dI'%((j-i-8)//4),b,i+8)
if __name__=='__main__':
    import sys
    from collections import Counter
    R=sys.argv[1]; C=Counter(); K=Counter(); ex={}
    for base in ('system/system','product','vendor'):
        for r,_,f in os.walk(R+base):
            for x in f:
                if x.endswith('.odex'):
                    w,sz,d,h=oat(os.path.join(r,x)); K[tuple(sorted(d))]+=1
                    q=(d['compiler-filter'],d.get('classpath'),d.get('compilation-reason'),d['concurrent-copying'],d['debuggable'],d.get('requires-image'))
                    C[q]+=1; ex.setdefault(q,x)
    print(K)
    for q,n in C.most_common(): print(n,q,ex[q])
    print(h)
