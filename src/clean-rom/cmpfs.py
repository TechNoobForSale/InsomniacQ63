# compare the new trees with the originals: content, owner, mode, label, time, links
import os,sys,hashlib
import os; W=os.environ['WORK']                  # working folder, see README
A=W+'/sup/m/'; B=W+'/new/m/'
def walk(R,p):
    t={}
    for r,d,f in os.walk(R+p):
        for x in d+f+(['.'] if r==R+p else []):
            q=os.path.normpath(os.path.join(r,x)); s=os.lstat(q)
            lab=os.getxattr(q,'security.selinux',follow_symlinks=False)
            xa=tuple(sorted(os.listxattr(q,follow_symlinks=False)))
            cap=os.getxattr(q,'security.capability',follow_symlinks=False) if 'security.capability' in xa else b''
            t[q[len(R):]]=(s.st_mode,s.st_uid,s.st_gid,lab,cap,os.readlink(q) if os.path.islink(q) else '',s.st_size if not os.path.isdir(q) else 0,int(s.st_mtime))
    return t
gone=[];meta=[];chg=[];new=[]
for p in ('system','product','vendor'):
    a,b=walk(A,p),walk(B,p)
    for k in a:
        if k not in b: gone.append(k); continue
        if a[k][:6]!=b[k][:6]: meta.append((k,a[k],b[k]))
        if a[k][7]!=b[k][7]: meta.append((k,'time'))
        if os.path.isfile(A+k) and not os.path.islink(A+k):
            if a[k][6]!=b[k][6] or open(A+k,'rb').read()!=open(B+k,'rb').read(): chg.append(k)
    new+=[k for k in b if k not in a]
print('gone',len(gone),sorted({'/'.join(g.split('/')[:4]) for g in gone})); print('new',new); print('meta',meta)
print('changed',len(chg)); print([c for c in chg if '/oat/' not in c and '/framework/arm' not in c])
